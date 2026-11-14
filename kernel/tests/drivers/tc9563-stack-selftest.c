// SPDX-License-Identifier: GPL-2.0-only
/* Real TC control, supplier and PCI lifecycles use private RAM hardware ops. */
#define TAG "tc9563-stack-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/i2c.h>
#include <kernel/power/regulator.h>
#include <kernel/pci/pwrctrl.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pci-internal.h"
#include "../../drivers/pci/pwrctrl/tc9563.h"
#include "../../drivers/power/regulator/core/regulator-private.h"

enum stack_mode {
	STACK_MAINLINE,
	STACK_LEGACY,
	STACK_MISSING_SUPPLY,
	STACK_SHORT_WRITE,
	STACK_SHORT_READ,
	STACK_GPIO_OFF,
	STACK_SUPPLY_OFF,
	STACK_PREPARE_ONLY,
	STACK_ACTIVE_UNREGISTER,
	STACK_MODES,
};

struct stack_fixture;

struct stack_rail {
	struct stack_fixture *test;
	device *dev;
	regulator_dev *rdev;
	regulator_desc desc;
	char name[64];
	unsigned int enables, disables;
	int disable_error;
	bool enabled;
};

struct stack_register {
	uint32_t address, value;
};

struct stack_fixture {
	uint64_t storage[1024];
	void *tree;
	device *host_dev, *gpio_dev, *i2c_dev, *control_dev;
	struct tc9563_control *control;
	struct stack_rail rails[2];
	gpio_chip chip;
	i2c_adapter adapter;
	pci_host_bridge host;
	pci_pwrctrl_group *group;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	struct stack_register registers[64];
	unsigned int register_count;
	enum stack_mode mode;
	unsigned int checks, failures, config_reads, config_writes;
	unsigned int gpio_requests, gpio_writes, transfers, writes, reads;
	int host_node, control_node;
	int gpio_error;
	bool gpio_output, gpio_value, registered, legacy, short_once;
	bool first_config_ready, bad_wire;
};

static struct stack_fixture stack_fixtures[STACK_MODES];
static bool stack_running;

static void stack_check(struct stack_fixture *test, bool condition, const char *message)
{
	test->checks++;
	if (!condition) {
		test->failures++;
		log_error("TC9563 stack self-test: %s", message);
	}
}

static int stack_gpio_request(gpio_chip *chip, unsigned int offset)
{
	struct stack_fixture *test = gpiochip_get_data(chip);

	if (offset != 28)
		return EINVAL;
	test->gpio_requests++;
	return 0;
}

static int stack_gpio_direction(gpio_chip *chip, unsigned int offset)
{
	struct stack_fixture *test = gpiochip_get_data(chip);

	(void)offset;
	return test->gpio_output ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static int stack_gpio_input(gpio_chip *chip, unsigned int offset)
{
	struct stack_fixture *test = gpiochip_get_data(chip);

	(void)offset;
	test->gpio_writes++;
	if (test->gpio_error)
		return test->gpio_error;
	test->gpio_output = false;
	return 0;
}

static int stack_gpio_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct stack_fixture *test = gpiochip_get_data(chip);

	(void)offset;
	test->gpio_writes++;
	if (test->gpio_error)
		return test->gpio_error;
	test->gpio_value = value;
	return 0;
}

static int stack_gpio_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct stack_fixture *test = gpiochip_get_data(chip);
	int r = stack_gpio_set(chip, offset, value);

	if (!r)
		test->gpio_output = true;
	return r;
}

static int stack_gpio_get(gpio_chip *chip, unsigned int offset)
{
	struct stack_fixture *test = gpiochip_get_data(chip);

	(void)offset;
	return test->gpio_value;
}

static const gpio_ops stack_gpio_ops = {
	.request = stack_gpio_request, .get_direction = stack_gpio_direction,
	.direction_input = stack_gpio_input, .direction_output = stack_gpio_output,
	.get = stack_gpio_get, .set = stack_gpio_set,
};

static int stack_gpio_probe(device *dev)
{
	struct stack_fixture *test = dev->data;
	int r;

	test->chip = (gpio_chip) {.dev = dev, .label = dev->id, .base = -1,
		.ngpio = 32, .ops = &stack_gpio_ops, .driver_data = test};
	r = gpiochip_prepare(&test->chip);
	if (!r)
		r = gpiochip_publish(&test->chip);
	if (r && test->chip.registered)
		dev->remove_pending = true;
	return r;
}

static int stack_gpio_remove(device *dev)
{
	struct stack_fixture *test = dev->data;

	return test->chip.registered ? gpiochip_remove(&test->chip) : 0;
}

static const driver stack_gpio_driver = {
	.id = "tc-stack-gpio", .type = DRIVER_GENERIC,
	.probe = stack_gpio_probe, .remove = stack_gpio_remove,
};

static int stack_rail_enable(regulator_dev *rdev)
{
	struct stack_rail *rail = regulator_get_drvdata(rdev);

	stack_check(rail->test, rail->dev->status == DEVICE_STARTED,
		    "supply operations use a real started generic provider");
	rail->enables++;
	rail->enabled = true;
	return 0;
}

static int stack_rail_disable(regulator_dev *rdev)
{
	struct stack_rail *rail = regulator_get_drvdata(rdev);

	rail->disables++;
	if (rail->disable_error)
		return rail->disable_error;
	rail->enabled = false;
	return 0;
}

static int stack_rail_enabled(regulator_dev *rdev)
{
	struct stack_rail *rail = regulator_get_drvdata(rdev);

	return rail->enabled;
}

static const regulator_ops stack_rail_ops = {
	.enable = stack_rail_enable, .disable = stack_rail_disable,
	.is_enabled = stack_rail_enabled,
};

static int stack_rail_probe(device *dev)
{
	struct stack_rail *rail = dev->data;
	regulator_config config = {.dev = dev, .of_node = &dev->of, .driver_data = rail};

	rail->desc = (regulator_desc) {.name = rail->name, .ops = &stack_rail_ops,
		.fixed_uV = rail == &rail->test->rails[0] ? 900000 : 1800000};
	rail->rdev = regulator_register(&rail->desc, &config);
	return rail->rdev ? 0 : errno ? errno : ENOMEM;
}

static int stack_rail_remove(device *dev)
{
	struct stack_rail *rail = dev->data;
	int r;

	if (!rail->rdev)
		return 0;
	r = regulator_unregister(rail->rdev);
	if (!r)
		rail->rdev = NULL;
	return r;
}

static const driver stack_rail_driver = {
	.id = "tc-stack-regulator", .type = DRIVER_REG,
	.probe = stack_rail_probe, .remove = stack_rail_remove,
};

static struct stack_register *stack_register(struct stack_fixture *test, uint32_t address)
{
	for (unsigned int i = 0; i < test->register_count; i++)
		if (test->registers[i].address == address)
			return &test->registers[i];
	if (test->register_count == ARRAY_SIZE(test->registers))
		return NULL;
	test->registers[test->register_count] = (struct stack_register) {.address = address};
	return &test->registers[test->register_count++];
}

static int stack_i2c_transfer(i2c_adapter *adapter, i2c_msg *messages, int count, int *done)
{
	struct stack_fixture *test = adapter->algo_data;
	struct stack_register *reg;
	uint32_t address, value;
	uint8_t *bytes;

	test->transfers++;
	*done = 0;
	if ((count != 1 && count != 2) || messages[0].addr != 0x77 ||
	    messages[0].flags || messages[0].len != (count == 1 ? 7 : 3) ||
	    !messages[0].buf || (count == 2 && (messages[1].addr != 0x77 ||
	    messages[1].flags != I2C_M_RD || messages[1].len != 4 || !messages[1].buf))) {
		test->bad_wire = true;
		return EINVAL;
	}
	bytes = messages[0].buf;
	address = (uint32_t)bytes[0] << 16 | (uint32_t)bytes[1] << 8 | bytes[2];
	reg = stack_register(test, address);
	if (!reg)
		return ENOSPC;
	if (count == 1) {
		value = (uint32_t)bytes[3] | (uint32_t)bytes[4] << 8 |
			(uint32_t)bytes[5] << 16 | (uint32_t)bytes[6] << 24;
		reg->value = value;
		test->writes++;
	} else {
		bytes = messages[1].buf;
		bytes[0] = reg->value;
		bytes[1] = reg->value >> 8;
		bytes[2] = reg->value >> 16;
		bytes[3] = reg->value >> 24;
		test->reads++;
	}
	*done = count;
	if (test->short_once) {
		test->short_once = false;
		*done = count - 1;
	}
	return 0;
}

static const i2c_algorithm stack_i2c_algorithm = {.master_xfer = stack_i2c_transfer};

static int stack_i2c_probe(device *dev)
{
	struct stack_fixture *test = dev->data;
	int r;

	strlcpy(test->adapter.name, dev->id, sizeof(test->adapter.name));
	test->adapter.dev = dev;
	test->adapter.of_node = &dev->of;
	test->adapter.algo = &stack_i2c_algorithm;
	test->adapter.algo_data = test;
	test->adapter.nr = -1;
	r = i2c_add_adapter(&test->adapter);

	if (r && test->adapter.registered)
		dev->remove_pending = true;
	return r;
}

static int stack_i2c_remove(device *dev)
{
	struct stack_fixture *test = dev->data;

	return test->adapter.registered ? i2c_del_adapter(&test->adapter) : 0;
}

static const driver stack_i2c_driver = {
	.id = "tc-stack-i2c", .type = DRIVER_I2C_BUS,
	.probe = stack_i2c_probe, .remove = stack_i2c_remove,
};

static int stack_config_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			     unsigned int where, unsigned int size, uint32_t *value)
{
	struct stack_fixture *test = host->sysdata;

	if (!test->config_reads) {
		struct stack_register *reset = stack_register(test, 0x801210);

		test->first_config_ready = test->group && test->control && reset &&
			pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ACTIVE &&
			test->control->resources && test->control->attempted &&
			test->control->powered && (reset->value & 0xc) == 0xc;
	}
	test->config_reads++;
	*value = UINT32_MAX;
	if (where + size > sizeof(test->config))
		return EINVAL;
	if (!bus && !devfn) {
		*value = 0;
		memcpy(value, test->config + where, size);
	}
	return 0;
}

static int stack_config_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			      unsigned int where, unsigned int size, uint32_t value)
{
	struct stack_fixture *test = host->sysdata;

	test->config_writes++;
	if (where + size > sizeof(test->config))
		return EINVAL;
	if (!bus && !devfn && !(where >= 0x10 && where < 0x28) && where != 0x30)
		memcpy(test->config + where, &value, size);
	return 0;
}

static int stack_find_control(struct stack_fixture *test)
{
	test->control_dev = device_find_by_node(test->tree, test->control_node);
	if (!test->control_dev)
		return ENODEV;
	if (!pci_pwrctrl_is_control(test->control_dev) || !test->control_dev->data ||
	    strcmp(test->control_dev->driver->id, "tc9563-pwrctrl"))
		return EINVAL;
	test->control = test->control_dev->data;
	return 0;
}

static int stack_release(struct stack_fixture *test)
{
	int r;

	if (test->registered || pci_host_registration_pending(&test->host)) {
		r = pci_unregister_host_bridge(&test->host);
		if (r)
			return r;
		test->registered = false;
	}
	if (test->group) {
		r = pci_pwrctrl_power_off(test->group);
		if (r)
			return r;
		r = pci_pwrctrl_destroy(test->group);
		if (r)
			return r;
		test->group = NULL;
	}
	return 0;
}

static int stack_host_probe(device *dev)
{
	struct stack_fixture *test = dev->data;
	int r;

	r = pci_pwrctrl_prepare(&test->host, &test->group);
	(void)stack_find_control(test);
	if (!r) {
		stack_check(test, !test->gpio_requests && !test->gpio_writes &&
			    !test->transfers && !test->rails[0].enables && !test->rails[1].enables,
			    "real prepare acquires suppliers without GPIO requests or hardware changes");
		if (test->mode == STACK_PREPARE_ONLY)
			return 0;
		r = pci_pwrctrl_power_on(test->group);
	}
	if (!r) {
		r = pci_register_host_bridge(&test->host);
		test->registered = !r || pci_host_registration_pending(&test->host);
	}
	if (r && test->group) {
		dev->remove_pending = true;
		dev->remove_detach_only = false;
	}
	return r;
}

static int stack_host_remove(device *dev)
{
	return stack_release(dev->data);
}

static const driver stack_host_driver = {
	.id = "tc-stack-host", .type = DRIVER_BUS,
	.probe = stack_host_probe, .remove = stack_host_remove,
};

static int stack_create(struct stack_fixture *test, const driver *drv, const char *path,
			void *data, device **out, unsigned int index)
{
	device *dev = device_create_by_driver(drv);

	if (!dev)
		return ENOMEM;
	*out = dev;
	dev->data = data;
	snprintf(dev->id, sizeof(dev->id), "tc-stack-%u-%u", test->mode, index);
	dev->of = (of_node) {.fdt = &test->tree, .node = of_path_offset(test->tree, path)};
	if (dev->of.node < 0)
		return EINVAL;
	return device_register(drv_system, dev);
}

static int stack_reg(void *tree, int node, unsigned int devfn, unsigned int bus)
{
	fdt32_t reg[] = {cpu_to_fdt32(bus << 16 | devfn << 8), 0, 0, 0, 0};

	return fdt_setprop(tree, node, "reg", reg, sizeof(reg));
}

static int stack_bridge(void *tree, int parent, const char *name, unsigned int devfn,
			unsigned int bus, bool legacy)
{
	int node = fdt_add_subnode(tree, parent, name);

	if (node < 0 || stack_reg(tree, node, devfn, bus) ||
	    fdt_setprop_u32(tree, node, "#address-cells", legacy ? 5 : 3) ||
	    fdt_setprop_u32(tree, node, "#size-cells", legacy ? 0 : 2))
		return -1;
	return node;
}

static int stack_tree(struct stack_fixture *test)
{
	static const char *const supplies[] = {
		"vddc-supply", "vdd18-supply", "vdd09-supply",
		"vddio1-supply", "vddio2-supply", "vddio18-supply",
	};
	fdt32_t reset[] = {cpu_to_fdt32(1), cpu_to_fdt32(28),
		cpu_to_fdt32(test->legacy ? 0 : 1)};
	fdt32_t remote[] = {cpu_to_fdt32(4), cpu_to_fdt32(0x77)};
	int node, host, root, usp;

	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "gpio");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(test->tree, node, "#gpio-cells", 2))
		return EIO;
	for (unsigned int i = 0; i < 2; i++) {
		node = fdt_add_subnode(test->tree, 0, i ? "rail-b" : "rail-a");
		if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 2 + i))
			return EIO;
	}
	node = fdt_add_subnode(test->tree, 0, "i2c");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "phandle", 4) ||
	    fdt_setprop_u32(test->tree, node, "#address-cells", 1) ||
	    fdt_setprop_u32(test->tree, node, "#size-cells", 0))
		return EIO;
	if (test->legacy) {
		node = fdt_add_subnode(test->tree, node, "control@77");
		if (node < 0 || fdt_setprop_string(test->tree, node, "compatible",
						   "qcom,pcie-i2c-ntn3") ||
		    fdt_setprop_u32(test->tree, node, "reg", 0x77) ||
		    fdt_setprop_u32(test->tree, node, "rc-index", 7) ||
		    fdt_setprop_u32(test->tree, node, "gpio-config-reg", 0x801208) ||
		    fdt_setprop_u32(test->tree, node, "ep-reset-reg", 0x801210) ||
		    fdt_setprop_u32(test->tree, node, "ep-reset-gpio-mask", 0xc))
			return EIO;
	}
	host = fdt_add_subnode(test->tree, 0, "host");
	if (host < 0 || fdt_setprop_u32(test->tree, host, "#address-cells", 3) ||
	    fdt_setprop_u32(test->tree, host, "#size-cells", 2))
		return EIO;
	if (test->legacy && (fdt_setprop_u32(test->tree, host, "cell-index", 7) ||
			     fdt_setprop_u32(test->tree, host, "linux,pci-domain", 42) ||
			     fdt_setprop_u32(test->tree, host, "pcie-i2c-phandle", 4) ||
			     fdt_setprop(test->tree, host, "qcom,ep-gpio", reset, sizeof(reset))))
		return EIO;
	root = stack_bridge(test->tree, host, "root", 0, 0, test->legacy);
	if (root < 0)
		return EIO;
	usp = stack_bridge(test->tree, root, "switch", 0, 1, test->legacy);
	if (usp < 0)
		return EIO;
	if (!test->legacy) {
		if (fdt_setprop_string(test->tree, usp, "compatible", "pci1179,0623") ||
		    fdt_setprop(test->tree, usp, "i2c-parent", remote, sizeof(remote)) ||
		    fdt_setprop(test->tree, usp, "resx-gpios", reset, sizeof(reset)))
			return EIO;
		for (unsigned int i = 0; i < TC9563_SUPPLIES; i++)
			if (fdt_setprop_u32(test->tree, usp, supplies[i], i == 0 || i == 2 ? 2 : 3))
				return EIO;
	}
	for (unsigned int slot = 1; slot <= 3; slot++) {
		const char *name = slot == 1 ? "port-a" : slot == 2 ? "port-b" : "port-c";

		node = stack_bridge(test->tree, usp, name, slot << 3, 2, test->legacy);
		if (node < 0)
			return EIO;
		if (slot == 3) {
			int function = fdt_add_subnode(test->tree, node, "function-zero");

			if (function < 0 || stack_reg(test->tree, function, 0, 5))
				return EIO;
			function = fdt_add_subnode(test->tree, node, "function-one");
			if (function < 0 || stack_reg(test->tree, function, 1, 5) ||
			    fdt_setprop_string(test->tree, function, "status", "disabled"))
				return EIO;
		}
	}
	test->host_node = of_path_offset(test->tree, "/host");
	test->control_node = of_path_offset(test->tree,
					     test->legacy ? "/i2c/control@77" :
					     "/host/root/switch");
	return test->host_node >= 0 && test->control_node >= 0 ? 0 : EIO;
}

static int stack_setup(struct stack_fixture *test)
{
	uint32_t identity = 0x7402fffe, class = 0xff000001;
	int r;

	r = stack_tree(test);
	if (r)
		return r;
	r = stack_create(test, &stack_gpio_driver, "/gpio", test, &test->gpio_dev, 0);
	if (!r)
		r = driver_call_probe(test->gpio_dev);
	if (r)
		return r;
	for (unsigned int i = 0; i < 2; i++) {
		struct stack_rail *rail = &test->rails[i];

		if (i && test->mode == STACK_MISSING_SUPPLY)
			continue;
		rail->test = test;
		snprintf(rail->name, sizeof(rail->name), "tc-stack-rail-%u-%u", test->mode, i);
		r = stack_create(test, &stack_rail_driver, i ? "/rail-b" : "/rail-a",
				 rail, &rail->dev, 1 + i);
		if (!r)
			r = driver_call_probe(rail->dev);
		if (r)
			return r;
	}
	r = stack_create(test, &stack_i2c_driver, "/i2c", test, &test->i2c_dev, 3);
	if (!r)
		r = driver_call_probe(test->i2c_dev);
	if (r)
		return r;
	r = stack_create(test, &stack_host_driver, "/host", test, &test->host_dev, 4);
	if (r)
		return r;
	memcpy(test->config, &identity, sizeof(identity));
	memcpy(test->config + 8, &class, sizeof(class));
	test->host = (pci_host_bridge) {
		.dev = test->host_dev, .sysdata = test, .of_fdt = test->tree,
		.of_node = test->host_node, .cfg_size = PCI_CFG_SPACE_SIZE,
		.domain = {.number = 0xff30 + test->mode},
		.ops = {.read = stack_config_read, .write = stack_config_write},
	};
	stack_register(test, 0x801208)->value = 0xa5a5f0ff;
	stack_register(test, 0x801210)->value = 0x112200f0;
	return 0;
}

static bool stack_no_actions(struct stack_fixture *test)
{
	return !test->gpio_requests && !test->gpio_writes && !test->transfers &&
		!test->rails[0].enables && !test->rails[1].enables &&
		!test->rails[0].disables && !test->rails[1].disables &&
		!test->config_reads && !test->config_writes;
}

static bool stack_no_votes(struct tc9563_control *control)
{
	for (unsigned int i = 0; i < TC9563_SUPPLIES; i++)
		if (control->votes[i])
			return false;
	return true;
}

static void stack_resources(struct stack_fixture *test)
{
	struct tc9563_control *control = test->control;

	stack_check(test, control && control->dev == test->control_dev && control->resources &&
		    test->control_dev->status == DEVICE_STARTED &&
		    control->plan.legacy == test->legacy,
		    "real TC factory probes and retains the correct transport profile");
	if (!control)
		return;
	stack_check(test, control->plan.function_mask == 3 &&
		    control->plan.available_functions == 1,
		    "both function declarations retain the disabled function-one policy");
	stack_check(test, control->reset && gpiod_get_offset(control->reset) == 28 &&
		    gpiod_get_flags(control->reset) ==
		    (test->legacy ? GPIO_ACTIVE_HIGH : GPIO_ACTIVE_LOW),
		    "real GPIO descriptor preserves the explicit binding polarity");
	if (test->legacy) {
		stack_check(test, !control->plan.owns_supplies && control->direct.client &&
			    control->direct.client->dev == test->control_dev &&
			    control->direct.client->owned_users == 1 && !control->remote &&
			    !test->adapter.users && control->plan.rc_index == 7,
			    "legacy uses the actual direct client and explicit external-power profile");
		for (unsigned int i = 0; i < TC9563_SUPPLIES; i++)
			stack_check(test, !control->supplies[i] && !control->votes[i],
				    "external-power profile invents no supply handles or votes");
	} else {
		stack_check(test, control->plan.owns_supplies && control->remote &&
			    !control->direct.client && test->adapter.users == 1 &&
			    !i2c_find_client(&test->adapter, 0x77),
			    "mainline owns a remote address without a synthetic I2C client");
		for (unsigned int i = 0; i < TC9563_SUPPLIES; i++) {
			regulator_dev *expected = test->rails[i == 0 || i == 2 ? 0 : 1].rdev;

			stack_check(test, control->supplies[i] &&
				    control->supplies[i]->rdev == expected,
				    "six real consumer handles reference exactly two RAM regulators");
		}
		stack_check(test, control->supplies[0] != control->supplies[2] &&
			    control->supplies[1] != control->supplies[3] &&
			    test->rails[0].rdev->open_count == 2 &&
			    test->rails[1].rdev->open_count == 4,
			    "shared rails retain independent consumer handles");
	}
	stack_check(test, i2c_del_adapter(&test->adapter) == EBUSY &&
		    i2c_shutdown_adapter(&test->adapter) == EBUSY,
		    "real TC transport leases block both adapter teardown paths");
}

static int stack_pci_cleanup(struct stack_fixture *test)
{
	int r = pci_unregister_host_bridge(&test->host);

	stack_check(test, !r && !test->host.root_bus && !test->host.device_count,
		    "actual PCI cleanup retires the enumerated endpoint before power off");
	if (!r)
		test->registered = false;
	return r;
}

static void stack_success(struct stack_fixture *test)
{
	struct tc9563_control *control = test->control;
	uint32_t config = stack_register(test, 0x801208)->value;
	uint32_t reset = stack_register(test, 0x801210)->value;
	unsigned int gpio_writes = test->gpio_writes;
	int r;

	stack_check(test, test->registered && test->host.device_count == 1 &&
		    test->host.root_bus && test->host.root_bus->devices &&
		    pci_dma_device(test->host.root_bus->devices) && test->first_config_ready,
		    "first real PCI config read observes ACTIVE group and completed TC backend");
	stack_check(test, pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ACTIVE &&
		    control && control->powered && control->attempted && !test->bad_wire &&
		    test->gpio_requests == 1 && test->gpio_output && test->gpio_value,
		    "completed hardware profile releases both physical and internal resets");
	if (test->legacy) {
		stack_check(test, config == (0xa5a5f0ffU & ~0xcU) &&
			    reset == (0x112200f0U | 0xcU) &&
			    test->writes == 4 && test->reads == 8 &&
			    !test->rails[0].enables && !test->rails[1].enables,
			    "legacy read-modify-write preserves unrelated bits without owned supply votes");
	} else {
		stack_check(test, config == 0xfffffff3U && reset == 0xc &&
			    test->writes == 4 && !test->reads &&
			    test->rails[0].enables == 1 && test->rails[1].enables == 1 &&
			    test->rails[0].rdev->use_count == 2 &&
			    test->rails[1].rdev->use_count == 4,
			    "mainline wire values and shared regulator enable counts are exact");
	}
	stack_check(test, pci_pwrctrl_power_off(test->group) == EBUSY &&
		    pci_pwrctrl_destroy(test->group) == EBUSY &&
		    test->gpio_writes == gpio_writes && control->powered,
		    "live PCI prevents any power-off or group destruction side effects");
	if (test->mode == STACK_ACTIVE_UNREGISTER) {
		stack_check(test, device_unregister(test->control_dev) == EBUSY &&
			    test->control_dev->unregistering && test->control_dev->remove_pending &&
			    !device_find_by_node(test->tree, test->control_node) &&
			    control->resources &&
			    control->powered && control->remote && control->reset,
			    "active control unregister retains every lease after generic unpublish");
		stack_check(test, pci_pwrctrl_check_ready(&test->host) == EPROBE_DEFER,
			    "draining control closes admission while existing PCI cleanup remains possible");
	}
	if (stack_pci_cleanup(test))
		return;
	if (test->mode == STACK_GPIO_OFF || test->mode == STACK_SUPPLY_OFF) {
		if (test->mode == STACK_GPIO_OFF)
			test->gpio_error = EIO;
		else
			test->rails[0].disable_error = EIO;
		stack_check(test, pci_pwrctrl_power_off(test->group) == EIO &&
			    pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ROLLBACK_PENDING &&
			    control->attempted && control->resources &&
			    control->remote && control->reset,
			    "failed off keeps the exact group, transport, reset and supplier ledger");
		stack_check(test, pci_pwrctrl_destroy(test->group) == EBUSY,
			    "failed off cannot discard the retained control");
		if (test->mode == STACK_GPIO_OFF)
			stack_check(test, test->rails[0].enabled && test->rails[1].enabled &&
				    test->rails[0].rdev->use_count == 2 &&
			    test->rails[1].rdev->use_count == 4,
				    "failed reset assertion leaves all successful supply votes held");
		else
			stack_check(test, control->votes[0] && test->rails[0].enabled &&
				    !test->rails[1].enabled &&
				    test->rails[0].rdev->use_count == 1 &&
				    !test->rails[1].rdev->use_count,
				    "partial reverse supply shutdown retains only the unfinished vote");
		test->gpio_error = 0;
		test->rails[0].disable_error = 0;
	}
	stack_check(test, !pci_pwrctrl_power_off(test->group) &&
		    pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_OFF &&
		    !control->attempted && !control->powered && stack_no_votes(control) &&
		    !test->gpio_value && !test->rails[0].enabled && !test->rails[1].enabled,
		    "checked off retry completes resets and every owned supply vote");
	r = pci_pwrctrl_destroy(test->group);
	stack_check(test, !r,
		    "checked destroy releases the real control only after PCI and power cleanup");
	if (!r)
		test->group = NULL;
	stack_check(test, !control->resources && !control->provider && !control->remote &&
		    !control->direct.client && !control->reset && !test->control_dev->parent,
		    "completed destroy releases actual transport and GPIO resources");
}

static int stack_cleanup(struct stack_fixture *test)
{
	device *devices[] = {test->host_dev, test->i2c_dev, test->rails[1].dev,
		test->rails[0].dev, test->gpio_dev};
	int r;

	test->gpio_error = 0;
	test->rails[0].disable_error = 0;
	test->rails[1].disable_error = 0;
	r = stack_release(test);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(devices); i++) {
		device *dev = devices[i];

		if (!dev || (!dev->parent && !dev->unregistering))
			continue;
		r = device_unregister(dev);
		if (r)
			return r;
	}
	return test->adapter.registered || test->chip.registered ||
		test->rails[0].rdev || test->rails[1].rdev ? EBUSY : 0;
}

static int stack_run(struct stack_fixture *test)
{
	int r, cleanup;

	r = stack_setup(test);
	if (r)
		goto out;
	r = pci_register_host_bridge(&test->host);
	test->registered = !r || pci_host_registration_pending(&test->host);
	stack_check(test, r == EPROBE_DEFER && !test->config_reads && !test->config_writes,
		    "required TC plan blocks the first config access before real prepare/on");
	if (r != EPROBE_DEFER) {
		r = EIO;
		goto out;
	}
	r = driver_call_probe(test->host_dev);
	if (test->mode == STACK_MISSING_SUPPLY) {
		stack_check(test, r == EPROBE_DEFER && test->group && stack_no_actions(test),
			    "missing real supply provider defers without any hardware or PCI action");
		if (test->control)
			stack_check(test, !test->control->resources && !test->control->remote &&
				    !test->control->reset && !test->rails[0].rdev->open_count,
				    "failed acquisition releases every already acquired supplier handle");
		r = r == EPROBE_DEFER ? 0 : EIO;
	} else if (test->mode == STACK_SHORT_WRITE || test->mode == STACK_SHORT_READ) {
		stack_check(test, r == EIO && !test->registered && !test->config_reads &&
			    !test->config_writes && !test->bad_wire && test->transfers == 1 &&
			    test->group && pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_OFF &&
			    test->control && !test->control->attempted && !test->control->powered &&
			    stack_no_votes(test->control) &&
			    !test->rails[0].enabled && !test->rails[1].enabled,
			    "short native message completion is EIO and rolls back before any PCI access");
		r = r == EIO ? 0 : EIO;
	} else if (test->mode == STACK_PREPARE_ONLY) {
		stack_check(test, !r && test->group && test->control &&
			    pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_UNKNOWN &&
			    stack_no_actions(test),
			    "actual resource-ready prepare does not infer or change hardware power");
		if (!r && test->control) {
			stack_resources(test);
			r = pci_pwrctrl_power_off(test->group);
			stack_check(test, !r && stack_no_actions(test),
				    "never-on off preserves unknown hardware without side effects");
			if (!r) {
				r = pci_pwrctrl_destroy(test->group);
				stack_check(test, !r && stack_no_actions(test),
					    "never-on destroy releases references with zero hardware side effects");
				if (!r)
					test->group = NULL;
			}
		}
	} else {
		stack_check(test, !r && test->control,
			    "real host probe completes TC and native PCI startup");
		if (!r && test->control) {
			stack_resources(test);
			stack_success(test);
		}
	}
out:
	cleanup = stack_cleanup(test);
	stack_check(test, !cleanup && !test->group && !test->registered &&
		    !test->adapter.registered && !test->chip.registered &&
		    !test->rails[0].rdev && !test->rails[1].rdev,
		    "complete real generic supplier teardown releases every provider");
	log_debug("TC9563 power RAM mode %u: %u checks, %u failures", test->mode,
		 test->checks, test->failures);
	return cleanup ? cleanup : r ? r : test->failures ? EIO : 0;
}

static int tc9563_power_selftest(void)
{
	unsigned int checks = 0, failures = 0;
	int r = 0;

	if (__atomic_exchange_n(&stack_running, true, __ATOMIC_ACQ_REL))
		return EBUSY;
	/* The production constructor owns the TC factory registration. */
	for (unsigned int mode = 0; mode < STACK_MODES; mode++) {
		struct stack_fixture *test = &stack_fixtures[mode];

		if (test->group || test->registered || test->adapter.registered ||
		    test->chip.registered ||
		    test->rails[0].rdev || test->rails[1].rdev) {
			r = stack_cleanup(test);
			if (r)
				break;
		}
		memzero(test, sizeof(*test));
		test->mode = mode;
		test->legacy = mode == STACK_LEGACY || mode == STACK_SHORT_READ;
		test->short_once = mode == STACK_SHORT_WRITE || mode == STACK_SHORT_READ;
		r = stack_run(test);
		checks += test->checks;
		failures += test->failures;
		if (r) {
			failures++;
			break;
		}
	}
	log_info("TC9563 power RAM self test done: %u checks, %u failures", checks, failures);
	__atomic_store_n(&stack_running, false, __ATOMIC_RELEASE);
	return r ? r : failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tc9563_power, "tc9563-power", "TC9563 full power stack RAM self test",
			 tc9563_power_selftest, SELFTEST_DEFAULT);
