// SPDX-License-Identifier: GPL-2.0-only
#define TAG "nxp-eusb2-test"
#include "../../drivers/soc/phy/nxp/nxp-eusb2-repeater.h"
#include<kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/i2c.h>
#include <kernel/power/regulator.h>
#include <kernel/tests/selftest.h>

enum fixture_event {
	FIXTURE_LOAD,
	FIXTURE_ENABLE,
	FIXTURE_DISABLE,
	FIXTURE_RESET,
	FIXTURE_WRITE,
};

struct fixture_event_record {
	enum fixture_event type;
	unsigned int index;
	uint32_t value;
};

struct nxp_fixture;

struct fixture_rail {
	struct nxp_fixture *fixture;
	unsigned int index;
};

struct nxp_fixture {
	struct device *bus_dev;
	struct device *consumer_dev;
	struct device *repeater_dev;
	struct nxp_eusb2 *repeater;
	struct fixture_rail rails[2];
	struct regulator_dev *rdevs[2];
	struct gpio_chip gpio;
	struct i2c_adapter adapter;
	struct i2c_client *client;
	struct fixture_event_record events[32];
	uint64_t storage[512];
	fdt tree;
	uint8_t registers[256];
	unsigned int events_count;
	unsigned int writes;
	unsigned int enabled[2];
	bool legacy;
	bool reset;
	bool ordering_error;
	int enable_error;
	int disable_error;
	int load_error;
	int reset_error;
	int write_limit;
};

struct consumer_data {
	struct phy *repeater;
};

struct bus_data {
	struct nxp_fixture *fixture;
};

static const uint32_t legacy_expected_loads[] = { 3500, 32000 };
static const uint32_t ptn3222_expected_loads[] = { 11000, 55000 };

static unsigned int passed, failed;

static void check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static void record_event(struct nxp_fixture *fixture, enum fixture_event type,
			 unsigned int index, uint32_t value)
{
	if (fixture->events_count < ARRAY_SIZE(fixture->events))
		fixture->events[fixture->events_count++] =
			(struct fixture_event_record) { type, index, value };
}

static int fixture_gpio_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct nxp_fixture *fixture = gpiochip_get_data(chip);

	(void)offset;
	if (!value && fixture->reset_error)
		return fixture->reset_error;
	fixture->reset = value;
	record_event(fixture, FIXTURE_RESET, 0, value);
	return 0;
}

static int fixture_gpio_set(gpio_chip *chip, unsigned int offset, bool value)
{
	return fixture_gpio_output(chip, offset, value);
}

static int fixture_gpio_input(gpio_chip *chip, unsigned int offset)
{
	(void)chip;
	(void)offset;
	return 0;
}

static int fixture_gpio_get(gpio_chip *chip, unsigned int offset)
{
	struct nxp_fixture *fixture = gpiochip_get_data(chip);

	(void)offset;
	return fixture->reset;
}

static const gpio_ops fixture_gpio_ops = {
	.direction_output = fixture_gpio_output,
	.direction_input = fixture_gpio_input,
	.set = fixture_gpio_set,
	.get = fixture_gpio_get,
};

static int fixture_rail_enable(regulator_dev *rdev)
{
	struct fixture_rail *rail = regulator_get_drvdata(rdev);
	struct nxp_fixture *fixture = rail->fixture;

	if (fixture->enable_error == (int)rail->index)
		return EIO;
	if (fixture->reset)
		fixture->ordering_error = true;
	fixture->enabled[rail->index]++;
	record_event(fixture, FIXTURE_ENABLE, rail->index,
		     fixture->enabled[rail->index]);
	return 0;
}

static int fixture_rail_disable(regulator_dev *rdev)
{
	struct fixture_rail *rail = regulator_get_drvdata(rdev);
	struct nxp_fixture *fixture = rail->fixture;

	if (fixture->disable_error == (int)rail->index)
		return EIO;
	if (!fixture->enabled[rail->index])
		return EINVAL;
	fixture->enabled[rail->index]--;
	record_event(fixture, FIXTURE_DISABLE, rail->index,
		     fixture->enabled[rail->index]);
	return 0;
}

static int fixture_rail_enabled(regulator_dev *rdev)
{
	struct fixture_rail *rail = regulator_get_drvdata(rdev);

	return !!rail->fixture->enabled[rail->index];
}

static unsigned int fixture_rail_mode(regulator_dev *rdev, int input_uV,
				      int output_uV, int load_uA)
{
	struct fixture_rail *rail = regulator_get_drvdata(rdev);
	struct nxp_fixture *fixture = rail->fixture;

	(void)input_uV;
	(void)output_uV;
	if (fixture->load_error == (int)rail->index)
		return 0;
	record_event(fixture, FIXTURE_LOAD, rail->index, load_uA);
	return REGULATOR_MODE_NORMAL;
}

static int fixture_rail_set_mode(regulator_dev *rdev, unsigned int mode)
{
	(void)rdev;
	(void)mode;
	return 0;
}

static const regulator_ops fixture_rail_ops = {
	.enable = fixture_rail_enable,
	.disable = fixture_rail_disable,
	.is_enabled = fixture_rail_enabled,
	.get_optimum_mode = fixture_rail_mode,
	.set_mode = fixture_rail_set_mode,
};

static int fixture_transfer(i2c_adapter *adapter, i2c_msg *messages,
			    int count, int *done)
{
	struct bus_data *bus = adapter->algo_data;
	struct nxp_fixture *fixture = bus->fixture;

	*done = 0;
	if (count != 1 || messages[0].len != 2 || (messages[0].flags & I2C_M_RD))
		return ENOTSUP;
	if (fixture->write_limit &&
	    fixture->writes >= (unsigned int)fixture->write_limit)
		return EIO;
	fixture->registers[messages[0].buf[0]] = messages[0].buf[1];
	record_event(fixture, FIXTURE_WRITE, messages[0].buf[0],
		     messages[0].buf[1]);
	fixture->writes++;
	*done = count;
	return 0;
}

static const i2c_algorithm fixture_i2c_algorithm = {
	.master_xfer = fixture_transfer,
};

static int fixture_bus_probe(struct device *dev)
{
	struct bus_data *bus = dev->data;
	struct nxp_fixture *fixture = bus->fixture;
	int r;

	strlcpy(fixture->adapter.name, "nxp-eusb2-test",
		sizeof(fixture->adapter.name));
	fixture->adapter.nr = -1;
	fixture->adapter.dev = dev;
	fixture->adapter.of_node = &dev->of;
	fixture->adapter.algo = &fixture_i2c_algorithm;
	fixture->adapter.algo_data = bus;
	r = i2c_add_adapter(&fixture->adapter);
	if (r)
		return r;
	fixture->client = i2c_find_client(&fixture->adapter, 0x4f);
	return fixture->client ? 0 : ENODEV;
}

static int fixture_bus_remove(struct device *dev)
{
	struct bus_data *bus = dev->data;
	struct nxp_fixture *fixture = bus->fixture;
	int r;

	r = fixture->adapter.registered ? i2c_del_adapter(&fixture->adapter) : 0;
	if (!r)
		fixture->client = NULL;
	return r;
}

static int fixture_consumer_probe(struct device *dev)
{
	struct consumer_data *consumer = dev->data;
	struct phy *repeater;
	int r;

	repeater = phy_get_fixed(dev, "usb-repeater", 0, 0);
	if (!repeater)
		return errno ? errno : EPROBE_DEFER;
	r = phy_set_mode(repeater, PHY_MODE_USB_DEVICE, 0);
	if (r) {
		(void)phy_put_checked(repeater);
		return r;
	}
	r = phy_init(repeater);
	if (r) {
		(void)phy_put_checked(repeater);
		return r;
	}
	consumer->repeater = repeater;
	return 0;
}

static int fixture_consumer_remove(struct device *dev)
{
	struct consumer_data *consumer = dev->data;
	int r;

	if (!consumer->repeater)
		return 0;
	r = phy_exit_checked(consumer->repeater);
	if (r)
		return r;
	r = phy_put_checked(consumer->repeater);
	if (!r)
		consumer->repeater = NULL;
	return r;
}

static const driver fixture_bus_driver = {
	.id = "nxp-eusb2-test-bus", .name = "NXP repeater test I2C bus",
	.type = DRIVER_I2C_BUS, .data_size = sizeof(struct bus_data),
	.probe = fixture_bus_probe, .remove = fixture_bus_remove,
};

static const driver fixture_consumer_driver = {
	.id = "nxp-eusb2-test-consumer",
	.name = "NXP repeater test PHY consumer",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct consumer_data),
	.probe = fixture_consumer_probe, .remove = fixture_consumer_remove,
};

static int fixture_tree(struct nxp_fixture *fixture)
{
	fdt32_t reset[] = {
		cpu_to_fdt32(13), cpu_to_fdt32(0),
		cpu_to_fdt32(fixture->legacy ? 0 : GPIO_ACTIVE_LOW),
	};
	fdt32_t overrides[] = {
		cpu_to_fdt32(0x40), cpu_to_fdt32(0x06),
		cpu_to_fdt32(0x22), cpu_to_fdt32(0x07),
		cpu_to_fdt32(0x65), cpu_to_fdt32(0x08),
		cpu_to_fdt32(0x03), cpu_to_fdt32(0x0a),
	};
	fdt32_t ignored_overrides[] = {
		cpu_to_fdt32(0x99), cpu_to_fdt32(0x06),
	};
	const char *compatible = fixture->legacy ? "nxp,eusb2-repeater" :
						   "nxp,ptn3222";
	const char *reset_property = fixture->legacy ? "reset-gpio" :
						       "reset-gpios";
	const char *vdd_low = fixture->legacy ? "vdd18-supply" : "vdd1v8-supply";
	const char *vdd_high = fixture->legacy ? "vdd3-supply" : "vdd3v3-supply";
	int bus, repeater, gpio, regulator_high, regulator_low, consumer;

	fixture->tree = fixture->storage;
	if (fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage)))
		return EIO;
	bus = fdt_add_subnode(fixture->tree, 0, "i2c");
	if (bus < 0 || fdt_setprop_u32(fixture->tree, bus, "#address-cells", 1) ||
	    fdt_setprop_u32(fixture->tree, bus, "#size-cells", 0))
		return EINVAL;
	gpio = fdt_add_subnode(fixture->tree, 0, "gpio");
	if (gpio < 0 || fdt_setprop_u32(fixture->tree, gpio, "phandle", 13) ||
	    fdt_setprop_u32(fixture->tree, gpio, "#gpio-cells", 2))
		return EINVAL;
	regulator_high = fdt_add_subnode(fixture->tree, 0, "regulator-high");
	if (regulator_high < 0 ||
	    fdt_setprop_u32(fixture->tree, regulator_high, "phandle", 11))
		return EINVAL;
	regulator_low = fdt_add_subnode(fixture->tree, 0, "regulator-low");
	if (regulator_low < 0 ||
	    fdt_setprop_u32(fixture->tree, regulator_low, "phandle", 12))
		return EINVAL;
	bus = of_path_offset(fixture->tree, "/i2c");
	repeater = fdt_add_subnode(fixture->tree, bus, "repeater@4f");
	if (repeater < 0 ||
	    fdt_setprop_u32(fixture->tree, repeater, "reg", 0x4f) ||
	    fdt_setprop_u32(fixture->tree, repeater, "phandle", 14) ||
	    fdt_setprop_string(fixture->tree, repeater, "compatible",
			       compatible) ||
	    fdt_setprop_u32(fixture->tree, repeater, vdd_high, 11) ||
	    fdt_setprop_u32(fixture->tree, repeater, vdd_low, 12) ||
	    fdt_setprop(fixture->tree, repeater, reset_property, reset,
			sizeof(reset)) ||
	    fdt_setprop(fixture->tree, repeater, "qcom,param-override-seq-c1",
			overrides, sizeof(overrides)) ||
	    fdt_setprop(fixture->tree, repeater, "qcom,param-override-seq-c2",
			ignored_overrides, sizeof(ignored_overrides)))
		return EINVAL;
	if (!fixture->legacy &&
	    fdt_setprop_u32(fixture->tree, repeater, "#phy-cells", 0))
		return EINVAL;
	consumer = fdt_add_subnode(fixture->tree, 0, "consumer");
	if (consumer < 0 ||
	    fdt_setprop_u32(fixture->tree, consumer, "usb-repeater", 14))
		return EINVAL;
	return 0;
}

static int fixture_device(struct nxp_fixture *fixture, const driver *drv,
			  const char *path, device *parent, device **out)
{
	of_node node = { .fdt = &fixture->tree };
	device *dev;
	int parent_node, r;

	node.node = of_path_offset(fixture->tree, path);
	if (node.node < 0)
		return EINVAL;
	if (drv->of && driver_find_by_node(fixture->tree, node.node,
					   &node.match) != drv)
		return ENODEV;
	dev = device_create_by_driver(drv);
	if (!dev)
		return ENOMEM;
	*out = dev;
	strlcpy(dev->id, drv->id, sizeof(dev->id));
	parent_node = of_parent_offset(fixture->tree, node.node);
	r = device_fill_of_node_with_parent(dev, &node, parent_node);
	if (r)
		return r;
	return device_register(parent, dev);
}

static int fixture_stop_device(device **slot)
{
	device *dev = *slot;
	int r;

	if (!dev)
		return 0;
	if (dev->parent || dev->unregistering) {
		r = device_unregister(dev);
		if (r)
			return r;
	}
	return 0;
}

static int fixture_free_device(device **slot)
{
	device *dev = *slot;

	if (!dev)
		return 0;
	if (dev->children || dev->remove_running || dev->status != DEVICE_STOPPED)
		return EBUSY;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
	*slot = NULL;
	return 0;
}

static int fixture_dispose_device(device **slot)
{
	int r;

	r = fixture_stop_device(slot);
	return r ? r : fixture_free_device(slot);
}

static bool fixture_event_is(struct nxp_fixture *fixture, unsigned int index,
			     enum fixture_event type, unsigned int event_index,
			     uint32_t value)
{
	return index < fixture->events_count &&
	       fixture->events[index].type == type &&
	       fixture->events[index].index == event_index &&
	       fixture->events[index].value == value;
}

static void fixture_clear_events(struct nxp_fixture *fixture)
{
	fixture->events_count = 0;
	fixture->writes = 0;
}

static int fixture_run_case(bool legacy)
{
	struct nxp_fixture *fixture = zalloc(sizeof(*fixture));
	struct consumer_data *consumer;
	struct bus_data *bus;
	regulator_config config;
	regulator_desc descs[2];
	of_node high_node, low_node;
	const driver *repeater_driver;
	const uint32_t *loads;
	int r = ENOMEM, cleanup;

	if (!fixture)
		return ENOMEM;
	fixture->legacy = legacy;
	fixture->enable_error = -1;
	fixture->disable_error = -1;
	fixture->load_error = -1;
	loads = legacy ? legacy_expected_loads : ptn3222_expected_loads;
	r = fixture_tree(fixture);
	if (r)
		goto cleanup;
	r = fixture_device(fixture, &fixture_bus_driver, "/i2c",
			   drv_system, &fixture->bus_dev);
	if (r)
		goto cleanup;
	bus = fixture->bus_dev->data;
	bus->fixture = fixture;
	r = driver_call_probe(fixture->bus_dev);
	if (r)
		goto cleanup;
	check(fixture->client != NULL, "enumerate the I2C repeater client");

	fixture->gpio = (struct gpio_chip) {
		.label = "nxp-eusb2-test-gpio", .dev = fixture->bus_dev,
		.ops = &fixture_gpio_ops, .driver_data = fixture, .ngpio = 1,
		.base = -1, .of_node_valid = true, .of_fdt = fixture->tree,
		.of_node = of_path_offset(fixture->tree, "/gpio"),
	};
	r = gpiochip_add(&fixture->gpio);
	if (r)
		goto cleanup;
	high_node = (of_node) { .fdt = &fixture->tree,
				.node = of_path_offset(fixture->tree,
							"/regulator-high") };
	low_node = (of_node) { .fdt = &fixture->tree,
			       .node = of_path_offset(fixture->tree,
							"/regulator-low") };
	descs[0] = (regulator_desc) {
		.name = legacy ? "nxp-eusb2-test-vdd3" : "nxp-eusb2-test-vdd3v3",
		.ops = &fixture_rail_ops, .fixed_uV = 3300000,
	};
	descs[1] = (regulator_desc) {
		.name = legacy ? "nxp-eusb2-test-vdd18" : "nxp-eusb2-test-vdd1v8",
		.ops = &fixture_rail_ops, .fixed_uV = 1800000,
	};
	for (unsigned int i = 0; i < 2; i++) {
		fixture->rails[i] = (struct fixture_rail) { fixture, i };
		config = (regulator_config) {
			.dev = fixture->bus_dev, .of_node = i ? &low_node : &high_node,
			.driver_data = &fixture->rails[i],
		};
		fixture->rdevs[i] = regulator_register(&descs[i], &config);
		if (!fixture->rdevs[i]) {
			r = errno ? errno : EIO;
			goto cleanup;
		}
	}

	r = fixture_device(fixture, &fixture_consumer_driver, "/consumer",
			   drv_system, &fixture->consumer_dev);
	if (r)
		goto cleanup;
	consumer = fixture->consumer_dev->data;
	r = driver_call_probe(fixture->consumer_dev);
	check(r == EPROBE_DEFER && fixture->consumer_dev->status == DEVICE_DEFERRED,
	      "PHY consumer defers until the repeater is available");

	repeater_driver = driver_find_by_id("nxp-eusb2-repeater");
	if (!repeater_driver) {
		r = ENODEV;
		goto cleanup;
	}
	r = fixture_device(fixture, repeater_driver, "/i2c/repeater@4f",
			   fixture->bus_dev, &fixture->repeater_dev);
	if (r)
		goto cleanup;
	fixture->repeater = fixture->repeater_dev->data;
	r = driver_call_probe(fixture->repeater_dev);
	check(!r && fixture->repeater_dev->status == DEVICE_STARTED &&
	      fixture->repeater->provider.registered &&
	      fixture->client->owned_users == 1,
	      "probe the repeater as the owned child of its I2C adapter");
	if (r)
		goto cleanup;

	fixture_clear_events(fixture);
	r = driver_call_probe(fixture->consumer_dev);
	check(!r && consumer->repeater && fixture->repeater->initialized,
	      "the deferred PHY consumer initializes the repeater");
	if (r)
		goto cleanup;
	check(fixture->events_count == 9 &&
	      fixture_event_is(fixture, 0, FIXTURE_LOAD, 0, loads[0]) &&
	      fixture_event_is(fixture, 1, FIXTURE_ENABLE, 0, 1) &&
	      fixture_event_is(fixture, 2, FIXTURE_LOAD, 1, loads[1]) &&
	      fixture_event_is(fixture, 3, FIXTURE_ENABLE, 1, 1) &&
	      fixture_event_is(fixture, 4, FIXTURE_RESET, 0, 1),
	      "load and enable 3.3 V before 1.8 V, then release reset");
	check(fixture_event_is(fixture, 5, FIXTURE_WRITE, 0x06, 0x40) &&
	      fixture_event_is(fixture, 6, FIXTURE_WRITE, 0x07, 0x22) &&
	      fixture_event_is(fixture, 7, FIXTURE_WRITE, 0x08, 0x65) &&
	      fixture_event_is(fixture, 8, FIXTURE_WRITE, 0x0a, 0x03),
	      "apply the c1 sequence as value/register pairs");
	check(!fixture->ordering_error && fixture->reset &&
	      fixture->enabled[0] == 1 && fixture->enabled[1] == 1,
	      "keep reset asserted until both supplies are enabled");
	check(fixture->repeater->lane.mode == PHY_MODE_USB_DEVICE,
	      "store the consumer role before repeater init");
	check(!phy_set_mode(consumer->repeater, PHY_MODE_USB_HOST, 0) &&
	      fixture->repeater->lane.mode == PHY_MODE_USB_HOST &&
	      fixture->events_count == 9,
	      "role changes do not rewrite I2C repeater tuning");

	check(!phy_exit_checked(consumer->repeater) &&
	      !fixture->reset && !fixture->enabled[0] &&
	      !fixture->enabled[1] && !fixture->repeater->initialized,
	      "assert reset and power down in the exit path");
	fixture_clear_events(fixture);
	fixture->enable_error = 1;
	r = phy_init(consumer->repeater);
	check(r == EIO && !fixture->enabled[0] && !fixture->enabled[1] &&
	      !fixture->reset && !fixture->repeater->initialized,
	      "a failed second supply rolls the first supply back");
	fixture->enable_error = -1;
	fixture_clear_events(fixture);
	fixture->load_error = 0;
	r = phy_init(consumer->repeater);
	check(r == EINVAL && !fixture->enabled[0] && !fixture->enabled[1],
	      "a load request failure prevents any supply enable");
	fixture->load_error = -1;
	fixture_clear_events(fixture);
	fixture->write_limit = 2;
	r = phy_init(consumer->repeater);
	check(r == EIO && fixture->writes == 2 && !fixture->reset &&
	      !fixture->enabled[0] && !fixture->enabled[1] &&
	      !fixture->repeater->initialized,
	      "an override write error restores reset and supplies");
	fixture_clear_events(fixture);
	fixture->disable_error = 1;
	r = phy_init(consumer->repeater);
	check(r == EIO && !fixture->repeater->initialized &&
	      phy_cleanup_pending(consumer->repeater, PHY_CLEANUP_INIT) &&
	      fixture->enabled[0] == 1 && fixture->enabled[1] == 1 &&
	      fixture->repeater->loaded == 3 && !fixture->reset,
	      "retain both supplies and load votes when rollback cannot disable 1.8 V");
	check(phy_exit_checked(consumer->repeater) == EIO &&
	      fixture->enabled[0] == 1 && fixture->enabled[1] == 1,
	      "failed initialization cleanup remains retryable");
	fixture->disable_error = -1;
	check(!phy_exit_checked(consumer->repeater) &&
	      !phy_cleanup_pending(consumer->repeater, PHY_CLEANUP_INIT) &&
	      !fixture->enabled[0] && !fixture->enabled[1] &&
	      !fixture->repeater->loaded,
	      "retry cleanup even though initialization never completed");
	fixture->write_limit = 0;
	fixture_clear_events(fixture);
	check(!phy_init(consumer->repeater) &&
	      fixture->repeater->initialized && fixture->reset &&
	      fixture->enabled[0] == 1 && fixture->enabled[1] == 1,
	      "retry initialization after injected errors");
	fixture->reset_error = EIO;
	check(phy_exit_checked(consumer->repeater) == EIO &&
	      fixture->reset && fixture->enabled[0] == 1 && fixture->enabled[1] == 1,
	      "a failed reset assertion retains both powered supplies");
	fixture->reset_error = 0;
	fixture->disable_error = 1;
	check(phy_exit_checked(consumer->repeater) == EIO && !fixture->reset &&
	      fixture->enabled[0] == 1 && fixture->enabled[1] == 1,
	      "a failed exit keeps 3.3 V until 1.8 V can be disabled");
	fixture->disable_error = -1;
	check(!phy_exit_checked(consumer->repeater) &&
	      !fixture->repeater->initialized && !fixture->repeater->loaded,
	      "power down the recovered repeater after exit retries");

	check(!fixture_dispose_device(&fixture->consumer_dev),
	      "remove the PHY consumer through its real callback");
	r = fixture_stop_device(&fixture->repeater_dev);
	check(!r && !fixture->repeater->provider.registered &&
	      !fixture->repeater->connection.client &&
	      fixture->client && !fixture->client->owned_users &&
	      !fixture->reset && !fixture->enabled[0] && !fixture->enabled[1],
	      "removal releases the PHY provider, I2C owner and supplies");
	if (r)
		goto cleanup;
	cleanup = fixture_free_device(&fixture->repeater_dev);
	fixture->repeater = NULL;
	if (cleanup)
		goto cleanup;
	check(!gpiochip_remove(&fixture->gpio),
	      "unregister the test GPIO provider");
	for (unsigned int i = 0; i < 2; i++)
		check(!regulator_unregister(fixture->rdevs[i]),
		      "unregister a test supply");
	memset(fixture->rdevs, 0, sizeof(fixture->rdevs));
	r = fixture_dispose_device(&fixture->bus_dev);
	if (r)
		goto cleanup;
	check(!fixture->adapter.registered && !fixture->client,
	      "remove the test adapter after its repeater child");

cleanup:
	if (fixture->consumer_dev) {
		cleanup = fixture_dispose_device(&fixture->consumer_dev);
		if (cleanup && !r)
			r = cleanup;
	}
	if (fixture->repeater_dev) {
		cleanup = fixture_dispose_device(&fixture->repeater_dev);
		if (cleanup && !r)
			r = cleanup;
	}
	if (fixture->gpio.registered)
		(void)gpiochip_remove(&fixture->gpio);
	for (unsigned int i = 0; i < 2; i++)
		if (fixture->rdevs[i] && !regulator_unregister(fixture->rdevs[i]))
			fixture->rdevs[i] = NULL;
	if (fixture->bus_dev) {
		cleanup = fixture_dispose_device(&fixture->bus_dev);
		if (cleanup && !r)
			r = cleanup;
	}
	if (fixture->consumer_dev || fixture->repeater_dev || fixture->bus_dev ||
	    fixture->gpio.registered || fixture->rdevs[0] || fixture->rdevs[1])
		return r ? r : EBUSY;
	free(fixture);
	return r;
}

static int nxp_eusb2_selftest(void)
{
	int r;

	passed = failed = 0;
	r = fixture_run_case(true);
	check(!r, "legacy vendor binding fixture");
	r = fixture_run_case(false);
	check(!r, "mainline PTN3222 binding fixture");
	log_info("=== NXP eUSB2 repeater self test: %u passed, %u failed ===",
		 passed, failed);
	r = failed ? EIO : 0;
	return r;
}

REGISTER_DRIVER_SELFTEST(nxp_eusb2, "nxp-eusb2",
			 "NXP eUSB2 repeater self test",
			 nxp_eusb2_selftest, SELFTEST_DEFAULT);
