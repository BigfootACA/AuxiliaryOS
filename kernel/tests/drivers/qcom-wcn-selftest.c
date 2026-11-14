// SPDX-License-Identifier: GPL-2.0-only
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/power/regulator.h>
#include <kernel/power/pwrseq.h>
#include <kernel/pci/pwrctrl.h>
#include <kernel/soc/clock.h>
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pwrctrl/qcom-wcn.h"
#include "../../drivers/pci/qcom-dw/qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-wcn-test"

enum wcn_test_mode {
	WCN_MAINLINE, WCN_DOWNSTREAM, WCN_LATE_SUPPLY, WCN_ENABLE_FAIL,
	WCN_DISABLE_FAIL, WCN_7850, WCN_KIWI, WCN_KIWI_UNPAIRED, WCN_TEST_MODES,
};

#define WCN_TEST_RAILS 8U
#define WCN_RAIL_MIN_UV 500000U
#define WCN_RAIL_STEP_UV 4000U
/* Bluetooth reset, as the vendor tree puts it: a PMIC GPIO, not on the TLMM. */
#define WCN_BT_ENABLE 3U
#define WCN_PMIC_PHANDLE 2U
#define WCN_KIWI_POWER_UP_MS 100U

/*
 * The vendor WCN7850 node's supplies in the order its PMU powers them, each
 * on rail <index> at the floor its qcom,<supply>-config asks for.
 */
static const struct {
	const char *supply;
	uint32_t microvolt;
} kiwi_rails[WCN_TEST_RAILS] = {
	{"vdd-wlan", 932000}, {"vdd-wlan-io", 1800000}, {"vdd-wlan-io12", 1200000},
	{"vdd-wlan-aon", 976000}, {"vdd-wlan-dig", 916000}, {"vdd-wlan-rfa2", 1316000},
	{"vdd-wlan-rfa1", 1860000}, {"vdd-wlan-ant-share", 1800000},
};

struct wcn_test;

struct wcn_rail {
	struct wcn_test *test;
	unsigned int index;
	unsigned int selector;
	bool enabled;
	regulator_dev *rdev;
	regulator_desc desc;
	char name[40];
};

struct wcn_test {
	uint64_t storage[1024];
	uint8_t config[PCI_CFG_SPACE_SIZE];
	void *tree;
	pci_host_bridge host;
	pci_pwrctrl_group *group;
	device *host_dev, *gpio_dev, *pmic_dev, *rail_devs[WCN_TEST_RAILS];
	gpio_chip chip, pmic_chip;
	pinctrl_dev *pins;
	unsigned int pin_states;
	clk_hw clock, *clocks[1];
	clk_provider clock_provider;
	char clock_name[40];
	struct wcn_rail rails[WCN_TEST_RAILS];
	unsigned int rail_count;
	enum wcn_test_mode mode;
	bool downstream, rf_clock, value, bt_value, output, pmic_output, fail_on, fail_off;
	bool clock_enabled;
	unsigned int reads, checks, failures;
	uint64_t wlan_on_ms, bt_on_ms;
	int events[32];
	unsigned int event_count;
};

static struct wcn_test fixtures[WCN_TEST_MODES];

/* A vendor WCN7850 node; the unpaired one's Bluetooth node has another WLAN reset. */
static bool kiwi(const struct wcn_test *test)
{
	return test->mode == WCN_KIWI || test->mode == WCN_KIWI_UNPAIRED;
}

static void check(struct wcn_test *test, bool result, const char *message)
{
	test->checks++;
	if (!result) {
		test->failures++;
		log_error("WCN power self-test: %s", message);
	}
}

static void event(struct wcn_test *test, int value)
{
	if (test->event_count < ARRAY_SIZE(test->events))
		test->events[test->event_count++] = value;
}

static bool rails_on(struct wcn_test *test, bool on)
{
	for (unsigned int i = 0; i < test->rail_count; i++)
		if (test->rails[i].enabled != on)
			return false;
	return true;
}

static int rail_enable(regulator_dev *rdev)
{
	struct wcn_rail *rail = regulator_get_drvdata(rdev);
	struct wcn_test *test = rail->test;

	if (test->downstream && !rail->index)
		check(test, test->pin_states == 7, "deferred pin configuration precedes the first rail enable");
	if (kiwi(test))
		check(test, WCN_RAIL_MIN_UV + rail->selector * WCN_RAIL_STEP_UV ==
		      kiwi_rails[rail->index].microvolt,
		      "each WCN7850 rail is at its DT floor when enabled");

	rail->enabled = true;
	event(rail->test, rail->index + 1);
	return 0;
}

static int rail_disable(regulator_dev *rdev)
{
	struct wcn_rail *rail = regulator_get_drvdata(rdev);

	rail->enabled = false;
	event(rail->test, -(int)(rail->index + 1));
	return 0;
}

static int rail_enabled(regulator_dev *rdev)
{
	struct wcn_rail *rail = regulator_get_drvdata(rdev);

	return rail->enabled;
}

static int rail_get_voltage(regulator_dev *rdev)
{
	struct wcn_rail *rail = regulator_get_drvdata(rdev);

	return (int)rail->selector;
}

static int rail_set_voltage(regulator_dev *rdev, unsigned int selector)
{
	struct wcn_rail *rail = regulator_get_drvdata(rdev);

	rail->selector = selector;
	return 0;
}

static const regulator_ops rail_ops = {
	.enable = rail_enable, .disable = rail_disable, .is_enabled = rail_enabled,
};

static const regulator_ops variable_rail_ops = {
	.enable = rail_enable, .disable = rail_disable, .is_enabled = rail_enabled,
	.get_voltage_sel = rail_get_voltage, .set_voltage_sel = rail_set_voltage,
};

static int rail_probe(device *dev)
{
	struct wcn_rail *rail = dev->data;
	regulator_config config = {.dev = dev, .of_node = &dev->of, .driver_data = rail};

	rail->desc = (regulator_desc) {.name = rail->name, .ops = &rail_ops,
		.fixed_uV = 1800000, .n_voltages = 1};
	if (kiwi(rail->test))
		rail->desc = (regulator_desc) {.name = rail->name, .ops = &variable_rail_ops,
			.min_uV = WCN_RAIL_MIN_UV, .uV_step = WCN_RAIL_STEP_UV, .n_voltages = 500};
	rail->rdev = regulator_register(&rail->desc, &config);
	return rail->rdev ? 0 : errno ? errno : ENOMEM;
}

static int rail_remove(device *dev)
{
	struct wcn_rail *rail = dev->data;
	int r = rail->rdev ? regulator_unregister(rail->rdev) : 0;

	if (!r)
		rail->rdev = NULL;
	return r;
}

static const driver rail_driver = {
	.id = "wcn-test-rail", .type = DRIVER_REG,
	.probe = rail_probe, .remove = rail_remove,
};

static int gpio_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	if (value && test->downstream)
		check(test, test->pin_states == 7,
		      "downstream switch controls and SOL pin states precede WLAN enable");

	check(test, offset == 16, "WLAN enable comes from the binding");
	if ((value && test->fail_on) || (!value && test->fail_off))
		return EIO;
	if (value)
		check(test, rails_on(test, true) && (!test->rf_clock || test->clock_enabled),
		      "input rails and the reference clock precede WLAN enable");
	test->value = value;
	if (value)
		test->wlan_on_ms = timer_read_milliseconds();
	event(test, value ? 100 : -100);
	return 0;
}

static int gpio_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct wcn_test *test = gpiochip_get_data(chip);
	int r = gpio_set(chip, offset, value);

	if (!r)
		test->output = true;
	return r;
}

static int gpio_direction(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	return test->output ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static int gpio_input(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	test->output = false;
	return 0;
}

static int gpio_get(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	return test->value;
}

static const gpio_ops wcn_gpio_ops = {
	.get_direction = gpio_direction, .direction_output = gpio_output,
	.direction_input = gpio_input,
	.set = gpio_set, .get = gpio_get,
};

/* The PMIC GPIO block the WCN7850's Bluetooth reset is on. */
static int pmic_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	check(test, offset == WCN_BT_ENABLE, "Bluetooth enable is the PMIC line the binding names");
	if (value) {
		check(test, rails_on(test, true) && test->clock_enabled,
		      "Bluetooth enable follows the shared rails and clock");
		test->bt_on_ms = timer_read_milliseconds();
	}
	test->bt_value = value;
	event(test, value ? 200 : -200);
	return 0;
}

static int pmic_output(gpio_chip *chip, unsigned int offset, bool value)
{
	struct wcn_test *test = gpiochip_get_data(chip);
	int r = pmic_set(chip, offset, value);

	if (!r)
		test->pmic_output = true;
	return r;
}

static int pmic_direction(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	return test->pmic_output ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static int pmic_input(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	test->pmic_output = false;
	return 0;
}

static int pmic_get(gpio_chip *chip, unsigned int offset)
{
	struct wcn_test *test = gpiochip_get_data(chip);

	(void)offset;
	return test->bt_value;
}

static const gpio_ops pmic_gpio_ops = {
	.get_direction = pmic_direction, .direction_output = pmic_output,
	.direction_input = pmic_input,
	.set = pmic_set, .get = pmic_get,
};

static int pmic_probe(device *dev)
{
	struct wcn_test *test = dev->data;
	int r;

	test->pmic_chip = (gpio_chip) {.dev = dev, .label = dev->id, .base = -1,
		.ngpio = 8, .ops = &pmic_gpio_ops, .driver_data = test};
	r = gpiochip_prepare(&test->pmic_chip);
	return r ? r : gpiochip_publish(&test->pmic_chip);
}

static int pmic_remove(device *dev)
{
	struct wcn_test *test = dev->data;

	return test->pmic_chip.registered ? gpiochip_remove(&test->pmic_chip) : 0;
}

static const driver pmic_driver = {
	.id = "wcn-test-pmic-gpio", .type = DRIVER_PINCTRL,
	.probe = pmic_probe, .remove = pmic_remove,
};

static int wcn_clock_enable(clk_hw *hw)
{
	struct wcn_test *test = hw->private;

	check(test, rails_on(test, true) && !test->value,
	      "reference clock follows the input rails and precedes WLAN enable");
	test->clock_enabled = true;
	return 0;
}

static void wcn_clock_disable(clk_hw *hw)
{
	struct wcn_test *test = hw->private;

	check(test, !test->value && rails_on(test, true),
	      "reference clock stops after WLAN disable and before input rails");
	test->clock_enabled = false;
}

static const clk_ops clock_ops = {.enable = wcn_clock_enable, .disable = wcn_clock_disable};

static int pin_state(pinctrl_dev *pins, of_node *node)
{
	struct wcn_test *test = pinctrl_get_drvdata(pins);
	uint32_t id;
	int r = of_read_u32(node, "test-state", &id);

	if (r || id > 2)
		return r ? r : EINVAL;
	test->pin_states |= BIT(id);
	return 0;
}

static const pinctrl_ops pin_ops = {.dt_node_apply = pin_state};
static const pinctrl_desc pin_desc = {.name = "wcn-test-pinctrl", .ops = &pin_ops};

static int gpio_probe(device *dev)
{
	struct wcn_test *test = dev->data;
	int r;

	test->chip = (gpio_chip) {.dev = dev, .label = dev->id, .base = -1,
		.ngpio = 32, .ops = &wcn_gpio_ops, .driver_data = test};
	snprintf(test->clock_name, sizeof(test->clock_name), "wcn-test-clock-%u", test->mode);
	test->clock = (clk_hw) {.name = test->clock_name, .ops = &clock_ops, .private = test};
	test->clocks[0] = &test->clock;
	test->clock_provider = (clk_provider) {.dev = dev, .clocks = test->clocks,
		.num_clocks = 1, .clock_cells = 0, .xlate = clk_provider_simple_xlate};
	r = clk_hw_register(&test->clock);
	if (!r)
		r = clk_provider_register(&test->clock_provider);
	if (!r)
		r = gpiochip_prepare(&test->chip);
	if (!r)
		r = gpiochip_publish(&test->chip);
	if (!r && test->downstream) {
		test->pins = pinctrl_register(&pin_desc, dev, test);
		if (!test->pins)
			r = errno ? errno : EIO;
	}
	return r;
}

static int gpio_remove(device *dev)
{
	struct wcn_test *test = dev->data;
	int r = test->chip.registered ? gpiochip_remove(&test->chip) : 0;

	if (!r && test->pins) {
		r = pinctrl_unregister(test->pins);
		if (!r)
			test->pins = NULL;
	}
	if (!r)
		r = clk_provider_unregister(&test->clock_provider);
	if (!r)
		r = clk_hw_unregister(&test->clock);
	return r;
}

static const driver gpio_driver = {
	.id = "wcn-test-gpio", .type = DRIVER_PINCTRL,
	.probe = gpio_probe, .remove = gpio_remove,
};

static int config_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
		       unsigned int where, unsigned int size, uint32_t *value)
{
	struct wcn_test *test = host->sysdata;

	if (!test->reads++) {
		check(test, test->value && rails_on(test, true) &&
		      pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ACTIVE,
		      "PCI config access follows completed endpoint power sequencing");
		if (kiwi(test))
			check(test, timer_read_milliseconds() - test->wlan_on_ms >= WCN_KIWI_POWER_UP_MS,
			      "a WCN7850 settles 100 ms after WLAN enable before the scan");
	}
	*value = UINT32_MAX;
	if (!bus && !devfn && where + size <= sizeof(test->config)) {
		*value = 0;
		memcpy(value, test->config + where, size);
	}
	return 0;
}

static int config_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			unsigned int where, unsigned int size, uint32_t value)
{
	struct wcn_test *test = host->sysdata;

	if (!bus && !devfn && where + size <= sizeof(test->config) &&
	    !(where >= 0x10 && where < 0x28) && where != 0x30)
		memcpy(test->config + where, &value, size);
	return 0;
}

static int host_release(struct wcn_test *test)
{
	int r;

	if (test->host.root_bus) {
		r = pci_unregister_host_bridge(&test->host);
		if (r)
			return r;
	}
	if (!test->group)
		return 0;
	r = pci_pwrctrl_power_off(test->group);
	if (!r)
		r = pci_pwrctrl_destroy(test->group);
	if (!r)
		test->group = NULL;
	return r;
}

static int host_probe(device *dev)
{
	struct wcn_test *test = dev->data;
	int r = pci_pwrctrl_prepare(&test->host, &test->group);

	if (!r)
		r = pci_pwrctrl_power_on(test->group);
	if (!r)
		r = pci_register_host_bridge(&test->host);
	if (r) {
		if (test->mode == WCN_ENABLE_FAIL) {
			static qcom_pcie failed;
			int result;

			failed.dev = dev;
			failed.power_group = test->group;
			result = qcom_pcie_probe_failed(&failed, "endpoint power on", r, true);

			test->group = failed.power_group;
			return result;
		}
		int cleanup = host_release(test);

		if (cleanup) {
			dev->remove_pending = true;
			dev->remove_detach_only = false;
		}
		return cleanup ? cleanup : r;
	}
	return 0;
}

static int host_remove(device *dev)
{
	return host_release(dev->data);
}

static const driver host_driver = {
	.id = "wcn-test-host", .type = DRIVER_GENERIC,
	.probe = host_probe, .remove = host_remove,
};

static int make_tree(struct wcn_test *test)
{
	static const char *const names[] = {
		"vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8",
	};
	static const char *const legacy[] = {
		"vdd-wlan-io", "vdd-wlan-io12", "vdd-wlan-aon", "vdd-wlan-dig",
		"vdd-wlan-rfa2", "vdd-wlan-rfa1",
	};
	fdt tree = test->tree = test->storage;
	fdt32_t gpio[] = {cpu_to_fdt32(1), cpu_to_fdt32(16), 0};
	fdt32_t bt[] = {cpu_to_fdt32(WCN_PMIC_PHANDLE), cpu_to_fdt32(WCN_BT_ENABLE), 0};
	fdt32_t config[] = {cpu_to_fdt32(1800000), cpu_to_fdt32(1800000), 0, 0,
		cpu_to_fdt32(1)};
	int node, pmu;

	test->rail_count = kiwi(test) ? WCN_TEST_RAILS : 6;
	if (fdt_create_empty_tree(tree, sizeof(test->storage)))
		return EIO;
	node = fdt_add_subnode(tree, 0, "gpio");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 1) ||
	    fdt_setprop_u32(tree, node, "#gpio-cells", 2) ||
	    fdt_setprop_u32(tree, node, "#clock-cells", 0))
		return EIO;
	if (kiwi(test)) {
		node = fdt_add_subnode(tree, 0, "pmic-gpio");
		if (node < 0 || fdt_setprop_u32(tree, node, "phandle", WCN_PMIC_PHANDLE) ||
		    fdt_setprop_u32(tree, node, "#gpio-cells", 2))
			return EIO;
	}
	if (test->downstream) {
		for (unsigned int i = 0; i < 3; i++) {
			char name[16];
			int state;

			snprintf(name, sizeof(name), "state%u", i);
			state = fdt_add_subnode(tree, of_path_offset(tree, "/gpio"), name);
			if (state < 0 || fdt_setprop_u32(tree, state, "phandle", 30 + i) ||
			    fdt_setprop_u32(tree, state, "test-state", i))
				return EIO;
		}
	}
	for (unsigned int i = 0; i < test->rail_count; i++) {
		char name[24];

		snprintf(name, sizeof(name), "rail%u", i);
		node = fdt_add_subnode(tree, 0, name);
		if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 10 + i))
			return EIO;
	}
	node = fdt_add_subnode(tree, 0, "host");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible",
	    test->downstream ? "qcom,pci-msm" : "qcom,sm8750-pcie") ||
	    fdt_setprop_u32(tree, node, "cell-index", 7) ||
	    fdt_setprop_u32(tree, node, "linux,pci-domain", 11))
		return EIO;
	if (!test->downstream) {
		node = fdt_add_subnode(tree, node, "wifi");
		if (node < 0 || fdt_setprop_string(tree, node, "compatible",
		    test->mode == WCN_7850 ? "pci17cb,1107" : "pci17cb,110e") ||
		    fdt_setprop_u32(tree, node, "vddaon-supply", 200))
			return EIO;
	}
	pmu = fdt_add_subnode(tree, 0, "pmu");
	if (pmu < 0 || fdt_setprop_string(tree, pmu, "compatible", kiwi(test) ?
	    "qcom,cnss-kiwi" : test->downstream ? "qcom,cnss-peach" :
	    test->mode == WCN_7850 ? "qcom,wcn7850-pmu" : "qcom,wcn7860-pmu") ||
	    fdt_setprop(tree, pmu, test->downstream ? "wlan-en-gpio" :
			 "wlan-enable-gpios", gpio, sizeof(gpio)))
		return EIO;
	if (test->downstream) {
		const char states[] = "sw_ctrl\0sw_ctrl_wl_cx\0sol_default";

		if (fdt_setprop(tree, pmu, "pinctrl-names", states, sizeof(states)))
			return EIO;
		for (unsigned int i = 0; i < 3; i++) {
			char property[16];

			snprintf(property, sizeof(property), "pinctrl-%u", i);
			if (fdt_setprop_u32(tree, pmu, property, 30 + i))
				return EIO;
		}
	}
	/* Listed last to first: the order comes from the binding, not the tree. */
	for (unsigned int i = test->rail_count; kiwi(test) && i--;) {
		fdt32_t floor[] = {cpu_to_fdt32(kiwi_rails[i].microvolt),
			cpu_to_fdt32(kiwi_rails[i].microvolt + 40000), 0, 0, cpu_to_fdt32(1)};
		char name[80];

		snprintf(name, sizeof(name), "%s-supply", kiwi_rails[i].supply);
		if (fdt_setprop_u32(tree, pmu, name, 10 + i))
			return EIO;
		snprintf(name, sizeof(name), "qcom,%s-config", kiwi_rails[i].supply);
		if (fdt_setprop(tree, pmu, name, floor, sizeof(floor)))
			return EIO;
	}
	if (kiwi(test)) {
		const char clock[] = "bt_rf_clk1";
		fdt32_t reset[] = {cpu_to_fdt32(1),
			cpu_to_fdt32(test->mode == WCN_KIWI_UNPAIRED ? 15 : 16), 0};

		node = fdt_add_subnode(tree, 0, "bt");
		if (node < 0 || fdt_setprop_string(tree, node, "compatible", "qcom,kiwi") ||
		    fdt_setprop(tree, node, "qcom,wl-reset-gpio", reset, sizeof(reset)) ||
		    fdt_setprop(tree, node, "qcom,bt-reset-gpio", bt, sizeof(bt)) ||
		    fdt_setprop_u32(tree, node, "clocks", 1) ||
		    fdt_setprop(tree, node, "clock-names", clock, sizeof(clock)))
			return EIO;
		pmu = fdt_path_offset(tree, "/pmu");
	}
	for (unsigned int i = 0; !kiwi(test) && i < 6; i++) {
		char name[80];
		const char *supply = test->downstream ? legacy[i] : names[i];

		snprintf(name, sizeof(name), "%s-supply", supply);
		if (fdt_setprop_u32(tree, pmu, name, 10 + i))
			return EIO;
		if (!test->downstream)
			continue;
		snprintf(name, sizeof(name), "qcom,%s-config", supply);
		if (fdt_setprop(tree, pmu, name, config, sizeof(config)))
			return EIO;
	}
	if (!test->downstream && fdt_setprop_u32(tree, pmu, "clocks", 1))
		return EIO;
	if (test->downstream)
		return fdt_setprop_u32(tree, pmu, "qcom,wlan-rc-num", 7) ? EIO : 0;
	node = fdt_add_subnode(tree, pmu, "regulators");
	if (node >= 0)
		node = fdt_add_subnode(tree, node, "ldo1");
	return node < 0 || fdt_setprop_u32(tree, node, "phandle", 200) ? EIO : 0;
}

static int probe(device *dev)
{
	int r;
	bool failed;

	while ((r = driver_call_probe(dev)) == EBUSY) {
		spinlock_lock(&dev->lock);
		failed = !dev->probe_running && dev->status == DEVICE_FAILED;
		spinlock_unlock(&dev->lock);
		if (failed)
			return r;
		task_yield();
	}
	return r == EALREADY ? 0 : r;
}

static int publish(struct wcn_test *test, const driver *drv, void *data,
		   const char *path, unsigned int index, device **out)
{
	device *dev = device_create_by_driver(drv);
	int r;

	if (!dev)
		return ENOMEM;
	*out = dev;
	dev->data = data;
	snprintf(dev->id, sizeof(dev->id), "wcn-test-%u-%u", test->mode, index);
	dev->of = (of_node) {.fdt = &test->tree, .node = of_path_offset(test->tree, path)};
	r = device_register(drv_system, dev);
	return r ? r : probe(dev);
}

static int run_mode(enum wcn_test_mode mode)
{
	struct wcn_test *test = &fixtures[mode];
	of_node source, target, resolved;
	int r;

	test->mode = mode;
	test->downstream = mode != WCN_MAINLINE && mode != WCN_7850;
	test->rf_clock = !test->downstream || kiwi(test);
	test->fail_on = mode == WCN_ENABLE_FAIL;
	r = make_tree(test);
	if (r)
		return r;
	source = (of_node) {.fdt = &test->tree, .node = of_path_offset(test->tree, "/pmu")};
	check(test, !qcom_wcn_pmu_target(&source, &target) &&
	      !qcom_wcn_pmu_for_target(&target, &resolved) && resolved.node == source.node,
	      "both binding directions resolve the same PMU without modifying the DT");
	r = publish(test, &gpio_driver, test, "/gpio", 0, &test->gpio_dev);
	if (r)
		return r;
	for (unsigned int i = 0; i < test->rail_count; i++) {
		struct wcn_rail *rail = &test->rails[i];
		char path[24];

		rail->test = test;
		rail->index = i;
		snprintf(rail->name, sizeof(rail->name), "wcn-rail-%u-%u", mode, i);
		if (mode == WCN_LATE_SUPPLY && i == 5)
			continue;
		snprintf(path, sizeof(path), "/rail%u", i);
		r = publish(test, &rail_driver, rail, path, i + 1, &test->rail_devs[i]);
		if (r)
			return r;
	}
	test->host_dev = device_create_by_driver(&host_driver);
	if (!test->host_dev)
		return ENOMEM;
	test->host_dev->data = test;
	snprintf(test->host_dev->id, sizeof(test->host_dev->id), "wcn-host-%u", mode);
	test->host_dev->of = (of_node) {.fdt = &test->tree,
		.node = of_path_offset(test->tree, "/host")};
	test->host = (pci_host_bridge) {.dev = test->host_dev, .sysdata = test,
		.of_fdt = test->tree, .of_node = test->host_dev->of.node,
		.ops = {.read = config_read, .write = config_write}};
	test->host.domain.number = 0xff40 + mode;
	test->config[0] = 0xcb;
	test->config[1] = 0x17;
	test->config[2] = mode == WCN_7850 || kiwi(test) ? 0x07 : 0x0e;
	test->config[3] = 0x11;
	test->config[10] = 0x80;
	test->config[11] = 0x02;
	check(test, pci_register_host_bridge(&test->host) == EPROBE_DEFER &&
	      !test->reads, "a missing power plan gates PCI enumeration");
	r = device_register(drv_system, test->host_dev);
	if (r)
		return r;
	r = probe(test->host_dev);
	if (mode == WCN_KIWI) {
		check(test, r == EPROBE_DEFER && !test->group && !test->reads &&
		      rails_on(test, false) && !test->value && !test->bt_value,
		      "a WCN7850 waits for the PMIC GPIO block its Bluetooth reset is on");
		r = publish(test, &pmic_driver, test, "/pmic-gpio", 20, &test->pmic_dev);
		if (r)
			return r;
		r = probe(test->host_dev);
	}
	if (mode == WCN_LATE_SUPPLY) {
		check(test, r == EPROBE_DEFER && !test->group && !test->reads &&
		      rails_on(test, false) && !test->value,
		      "a declared unavailable input defers without powering or scanning");
		r = publish(test, &rail_driver, &test->rails[5], "/rail5", 6, &test->rail_devs[5]);
		if (r)
			return r;
		r = probe(test->host_dev);
	}
	if (mode == WCN_KIWI_UNPAIRED) {
		check(test, r == EINVAL && !test->group && !test->reads &&
		      rails_on(test, false) && !test->value && !test->clock_enabled,
		      "a qcom,kiwi node that does not share the WLAN reset is refused");
	} else if (mode == WCN_ENABLE_FAIL) {
		check(test, !r && test->host_dev->status == DEVICE_STARTED &&
		      !test->group && !test->reads &&
		      rails_on(test, false) && !test->value,
		      "WLAN failure rolls back every input and keeps the controller bound");
		check(test, pci_register_host_bridge(&test->host) == EPROBE_DEFER &&
		      !test->reads && !test->host.root_bus,
		      "a retained controller cannot scan an unpowered endpoint");
		check(test, test->event_count >= 6 &&
		      test->events[test->event_count - 1] == -1 &&
		      test->events[test->event_count - 6] == -6,
		      "failed power-on releases input rails in reverse order");
	} else {
		check(test, !r && test->reads && test->value && test->host.device_count == 1 &&
		      pci_pwrctrl_has_requirements(test->group),
		      "the real WCN control reaches ACTIVE before the host scan");
		if (mode == WCN_DISABLE_FAIL) {
			test->fail_off = true;
			check(test, pci_pwrctrl_power_off(test->group) == EBUSY && test->value,
			      "a registered PCI host retains endpoint power");
			check(test, !pci_unregister_host_bridge(&test->host) &&
			      pci_pwrctrl_power_off(test->group) == EIO &&
			      pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ROLLBACK_PENDING &&
			      rails_on(test, true) && pci_pwrctrl_destroy(test->group) == EBUSY,
			      "failed disable retains suppliers and the plan for a checked retry");
			test->fail_off = false;
		}
		if (mode == WCN_KIWI) {
			unsigned int first = 0;

			while (first < test->event_count && test->events[first] != 1)
				first++;
			for (unsigned int i = 0; i <= test->rail_count; i++)
				check(test, first + i < test->event_count &&
				      test->events[first + i] == (i < test->rail_count ? (int)i + 1 : 100),
				      "WCN7850 powers its eight rails in binding order, then WLAN enable");
			check(test, test->clock_enabled,
			      "the Bluetooth node sharing the WLAN reset supplies the RF clock");
		}
	}
	if (mode == WCN_KIWI) {
		device client = {0};
		struct pwrseq_desc *bt;

		/* WLAN holds the shared inputs; Bluetooth adds only its own enable. */
		client.of = (of_node) {.fdt = &test->tree,
			.node = fdt_path_offset(test->tree, "/bt")};
		bt = pwrseq_get(&client, "bluetooth");
		check(test, bt && !pwrseq_enable(bt) && test->bt_value && test->value,
		      "the Bluetooth node sharing the WLAN reset powers up on its PMIC line");
		check(test, bt && timer_read_milliseconds() - test->bt_on_ms >= WCN_KIWI_POWER_UP_MS,
		      "Bluetooth power-up waits the WCN7850's 100 ms");
		check(test, bt && !pwrseq_disable(bt) && !test->bt_value && test->value &&
		      rails_on(test, true) && test->clock_enabled,
		      "Bluetooth power-off leaves the inputs WLAN still holds");
		check(test, bt && !pwrseq_put(bt), "release the Bluetooth power sequence");
	}
	r = host_release(test);
	if (r)
		return r;
	check(test, !test->value && !test->clock_enabled && rails_on(test, false),
	      "final power-off balances every vote");
	r = device_unregister(test->host_dev);
	for (unsigned int i = 0; !r && i < test->rail_count; i++)
		r = device_unregister(test->rail_devs[i]);
	if (!r && test->pmic_dev)
		r = device_unregister(test->pmic_dev);
	if (!r)
		r = device_unregister(test->gpio_dev);
	log_debug("WCN power RAM mode %u: %u checks, %u failures", mode, test->checks, test->failures);
	return r ? r : test->failures ? EIO : 0;
}

struct rollback_test {
	device parent, consumer;
	unsigned int on[3], off[3], order[3], count;
	int fail_on, fail_off;
	bool fail_post;
};

static struct rollback_test rollback_fixture;

static int rollback_match(struct pwrseq_device *p, device *consumer)
{
	struct rollback_test *t = pwrseq_device_get_drvdata(p);

	return consumer == &t->consumer;
}

static int rollback_event(struct pwrseq_device *p, unsigned int unit, bool on)
{
	struct rollback_test *t = pwrseq_device_get_drvdata(p);

	if (on) {
		t->on[unit]++;
		return t->fail_on == (int)unit ? EIO : 0;
	}
	if (t->fail_off == (int)unit)
		return EAGAIN;
	t->off[unit]++;
	if (t->count < ARRAY_SIZE(t->order))
		t->order[t->count++] = unit;
	return 0;
}

static int rollback_inputs_on(struct pwrseq_device *p)
{
	return rollback_event(p, 0, true);
}

static int rollback_inputs_off(struct pwrseq_device *p)
{
	return rollback_event(p, 0, false);
}

static int rollback_middle_on(struct pwrseq_device *p)
{
	return rollback_event(p, 1, true);
}

static int rollback_middle_off(struct pwrseq_device *p)
{
	return rollback_event(p, 1, false);
}

static int rollback_last_on(struct pwrseq_device *p)
{
	return rollback_event(p, 2, true);
}

static int rollback_last_off(struct pwrseq_device *p)
{
	return rollback_event(p, 2, false);
}

static int rollback_post(struct pwrseq_device *p)
{
	struct rollback_test *t = pwrseq_device_get_drvdata(p);

	return t->fail_post ? EIO : 0;
}

static int test_rollback(struct wcn_test *test)
{
	struct rollback_test *t = &rollback_fixture;
	const struct pwrseq_unit_data inputs = {.name = "inputs",
		.enable = rollback_inputs_on, .disable = rollback_inputs_off};
	const struct pwrseq_unit_data *const middle_deps[] = {&inputs, NULL};
	const struct pwrseq_unit_data middle = {.name = "middle", .deps = middle_deps,
		.enable = rollback_middle_on, .disable = rollback_middle_off};
	const struct pwrseq_unit_data *const last_deps[] = {&middle, NULL};
	const struct pwrseq_unit_data last = {.name = "last", .deps = last_deps,
		.enable = rollback_last_on, .disable = rollback_last_off};
	const struct pwrseq_target_data hold = {.name = "hold", .unit = &inputs};
	const struct pwrseq_target_data full = {.name = "full", .unit = &last,
		.post_enable = rollback_post};
	const struct pwrseq_target_data *const targets[] = {&hold, &full, NULL};
	const struct pwrseq_config config = {.parent = &t->parent, .drvdata = t,
		.match = rollback_match, .targets = targets};

	for (unsigned int fault = 0; fault < 4; fault++) {
		struct pwrseq_device *p;
		struct pwrseq_desc *shared, *desc;
		unsigned int first = fault ? 1 : 0, end = fault < 3 ? fault : 2;

		memset(t, 0, sizeof(*t));
		t->parent.status = DEVICE_STARTED;
		t->fail_on = fault;
		t->fail_off = -1;
		t->fail_post = fault == 3;
		p = pwrseq_device_register(&config);
		if (!p)
			return errno ? errno : ENOMEM;
		shared = pwrseq_get(&t->consumer, "hold");
		desc = pwrseq_get(&t->consumer, "full");
		check(test, shared && desc, "rollback fixture acquires both targets");
		if (!shared || !desc)
			goto done;
		if (fault)
			check(test, !pwrseq_enable(shared),
			      "another consumer holds the shared input");
		check(test, pwrseq_enable(desc) == EIO &&
		      pwrseq_get_state(desc) == PWRSEQ_STATE_OFF,
		      "each enable failure returns the descriptor to OFF");
		check(test, t->count == end - first + 1,
		      "rollback disables exactly the acquired private units");
		for (unsigned int i = 0; i < 3; i++)
			check(test, t->on[i] == (i <= end) &&
			      t->off[i] == (i >= first && i <= end),
			      "failed enable preserves shared refs and leaves later units untouched");
		for (unsigned int i = 0; i < t->count; i++)
			check(test, t->order[i] == end - i,
			      "rollback follows reverse dependency order");
		if (!fault) {
			t->fail_off = 0;
			check(test, pwrseq_enable(desc) == EAGAIN &&
			      pwrseq_get_state(desc) == PWRSEQ_STATE_UNKNOWN &&
			      pwrseq_put(desc) == EBUSY && pwrseq_enable(desc) == EBUSY,
			      "failed first-unit cleanup retains ownership before any unit is active");
			t->fail_off = -1;
			check(test, !pwrseq_disable(desc) && t->on[0] == t->off[0],
			      "retry releases the failed unit exactly once");
		}
		t->fail_on = -1;
		t->fail_post = false;
		for (unsigned int cycle = 0; cycle < 2; cycle++) {
			unsigned int before = t->on[0];

			check(test, !pwrseq_enable(desc) && t->on[0] == before + !fault,
			      "retry reacquires private units without changing an existing shared vote");
			check(test, !pwrseq_disable(desc), "each retry releases its references");
		}
		check(test, !pwrseq_disable(shared),
		      "the original consumer releases its shared vote");
		for (unsigned int i = 0; i < 3; i++)
			check(test, t->on[i] == t->off[i],
			      "every unit refcount returns to its original value");
done:
		t->fail_on = t->fail_off = -1;
		t->fail_post = false;
		if (desc) {
			check(test, !pwrseq_disable(desc), "drain the rollback target");
			check(test, !pwrseq_put(desc), "release the rollback target");
		}
		if (shared) {
			check(test, !pwrseq_disable(shared), "drain the shared target");
			check(test, !pwrseq_put(shared), "release the shared target");
		}
		check(test, !pwrseq_device_unregister(p),
		      "unregister the drained rollback provider");
		if (test->failures)
			return EIO;
	}
	return 0;
}

static int wcn_selftest(void)
{
	struct wcn_test *test = &fixtures[WCN_MAINLINE];
	of_node target, pmu;
	int node, r;

	r = make_tree(test);
	if (r)
		return r;
	target = (of_node) {.fdt = &test->tree,
		.node = of_path_offset(test->tree, "/host/wifi")};
	r = fdt_setprop_u32(test->tree, target.node, "vddaon-supply", 0xdead);
	check(test, !r && qcom_wcn_pmu_for_target(&target, &pmu) == EINVAL,
	      "dangling AON supplies are rejected");
	r = test_rollback(test);
	if (r)
		return r;
	test = &fixtures[WCN_DOWNSTREAM];
	test->downstream = true;
	r = make_tree(test);
	if (r)
		return r;
	target = (of_node) {.fdt = &test->tree,
		.node = of_path_offset(test->tree, "/host")};
	check(test, !qcom_wcn_pmu_for_target(&target, &pmu),
	      "downstream RC selection uses cell-index rather than the PCI domain");
	node = fdt_add_subnode(test->tree, 0, "other-pmu");
	if (node < 0 || fdt_setprop_string(test->tree, node, "compatible", "qcom,cnss-peach") ||
	    fdt_setprop_u32(test->tree, node, "qcom,wlan-rc-num", 7))
		return EIO;
	target.node = of_path_offset(test->tree, "/host");
	check(test, qcom_wcn_pmu_for_target(&target, &pmu) == EEXIST,
	      "ambiguous downstream power owners are rejected");
	node = of_path_offset(test->tree, "/other-pmu");
	r = fdt_setprop_string(test->tree, node, "status", "disabled");
	target.node = of_path_offset(test->tree, "/host");
	check(test, !r && !qcom_wcn_pmu_for_target(&target, &pmu),
	      "disabled duplicate owners are ignored");
	node = of_path_offset(test->tree, "/pmu");
	r = fdt_setprop(test->tree, node, "qcom,wlan-rc-num", "bad", 3);
	target.node = of_path_offset(test->tree, "/host");
	check(test, !r && qcom_wcn_pmu_for_target(&target, &pmu) == EINVAL,
	      "malformed downstream RC properties cannot bypass the power gate");
	for (unsigned int i = 0; i < WCN_TEST_MODES; i++) {
		r = run_mode(i);

		if (r)
			return r;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(qcom_wcn, "qcom-wcn", "WCN PMU binding and power sequencing",
			 wcn_selftest, SELFTEST_DEFAULT);
