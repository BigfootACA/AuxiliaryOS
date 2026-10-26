// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (C) 2024 Linaro Ltd. */
/*
 * Qualcomm WCN PMU power sequencing for WLAN and Bluetooth, adapted from
 * Linux pwrseq-qcom-wcn. The PMU powers its internal LDOs, which the WLAN
 * function lists as supplies, once its inputs, reference clock and enable
 * line are up.
 */
#define TAG "qcom-wcn-pmu"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/kernel.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/pci/pwrctrl.h>
#include <kernel/power/regulator.h>
#include <kernel/power/pwrseq.h>
#include <kernel/soc/clock.h>
#include <kernel/task/sync.h>

#define WCN_PMU_MAX_SUPPLIES  8U
#define WCN_PMU_MAX_CONSUMERS 4U

struct wcn_pmu_data {
	const char *const *supplies;
	unsigned int supply_count;
	unsigned int power_up_delay_ms;
	bool legacy;
};

struct wcn_pmu;

struct wcn_pmu_consumer {
	struct wcn_pmu *pmu;
	pci_pwrctrl_provider *provider;
	struct pwrseq_desc *sequence;
	bool powered;
};

struct wcn_pmu {
	device *dev;
	const struct wcn_pmu_data *data;
	mutex lock;
	regulator *supplies[WCN_PMU_MAX_SUPPLIES];
	clk *clock;
	gpio_desc *wlan_enable;
	gpio_desc *bt_enable;
	bool wlan_requested;
	bool bt_requested;
	bool clock_on;
	unsigned int enabled_supplies;
	struct pwrseq_device *sequence;
	struct wcn_pmu_consumer consumers[WCN_PMU_MAX_CONSUMERS];
	unsigned int consumer_count;
};

static const char *const wcn7850_supplies[] = {
	"vdd", "vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8",
};

static const char *const wcn7860_supplies[] = {
	"vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8",
};

static const char *const wcn7860_legacy_supplies[] = {
	"vdd-wlan-io", "vdd-wlan-io12", "vdd-wlan-aon", "vdd-wlan-dig",
	"vdd-wlan-rfa2", "vdd-wlan-rfa1",
};

static const struct wcn_pmu_data wcn7850_data = {
	.supplies = wcn7850_supplies,
	.supply_count = ARRAY_SIZE(wcn7850_supplies),
	.power_up_delay_ms = 50,
};

static const struct wcn_pmu_data wcn7860_data = {
	.supplies = wcn7860_supplies,
	.supply_count = ARRAY_SIZE(wcn7860_supplies),
	.power_up_delay_ms = 50,
};

static const struct wcn_pmu_data wcn7860_legacy_data = {
	.supplies = wcn7860_legacy_supplies,
	.supply_count = ARRAY_SIZE(wcn7860_legacy_supplies),
	.power_up_delay_ms = 50,
	.legacy = true,
};

static int wcn_pmu_disable_inputs(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);
	int r;

	if (pmu->clock_on) {
		clk_disable_unprepare(pmu->clock);
		pmu->clock_on = false;
	}
	while (pmu->enabled_supplies) {
		regulator *supply = pmu->supplies[pmu->enabled_supplies - 1];

		if (supply && (r = regulator_disable(supply)))
			return r;
		pmu->enabled_supplies--;
	}
	return 0;
}

static int wcn_pmu_enable_inputs(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);
	int r;

	while (pmu->enabled_supplies < pmu->data->supply_count) {
		regulator *supply = pmu->supplies[pmu->enabled_supplies];

		if (supply && (r = regulator_enable(supply)))
			return r;
		pmu->enabled_supplies++;
	}
	if (pmu->clock) {
		r = clk_prepare_enable(pmu->clock);
		if (r)
			return r;
		pmu->clock_on = true;
	}
	return 0;
}

static int wcn_pmu_wlan_on(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);

	return pmu->wlan_enable ? gpiod_set_value(pmu->wlan_enable, true) : 0;
}

static int wcn_pmu_wlan_off(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);

	return pmu->wlan_enable ? gpiod_set_value(pmu->wlan_enable, false) : 0;
}

static int wcn_pmu_bt_on(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);

	return pmu->bt_enable ? gpiod_set_value(pmu->bt_enable, true) : ENODEV;
}

static int wcn_pmu_bt_off(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);

	return pmu->bt_enable ? gpiod_set_value(pmu->bt_enable, false) : 0;
}

static int wcn_pmu_ready(struct pwrseq_device *sequence)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);

	msleep(pmu->data->power_up_delay_ms);
	return 0;
}

static const struct pwrseq_unit_data wcn_inputs = {
	.name = "inputs",
	.enable = wcn_pmu_enable_inputs,
	.disable = wcn_pmu_disable_inputs,
};

static const struct pwrseq_unit_data *const wcn_deps[] = {&wcn_inputs, NULL};
static const struct pwrseq_unit_data wcn_wlan = {
	.name = "wlan-enable", .deps = wcn_deps,
	.enable = wcn_pmu_wlan_on, .disable = wcn_pmu_wlan_off,
};
static const struct pwrseq_unit_data wcn_bt = {
	.name = "bluetooth-enable", .deps = wcn_deps,
	.enable = wcn_pmu_bt_on, .disable = wcn_pmu_bt_off,
};
static const struct pwrseq_target_data wcn_wlan_target = {
	.name = "wlan", .unit = &wcn_wlan, .post_enable = wcn_pmu_ready,
};
static const struct pwrseq_target_data wcn_bt_target = {
	.name = "bluetooth", .unit = &wcn_bt, .post_enable = wcn_pmu_ready,
};
static const struct pwrseq_target_data *const wcn_targets[] = {
	&wcn_wlan_target, &wcn_bt_target, NULL,
};

static int wcn_pmu_consumer_power(pci_pwrctrl_provider *provider, bool on)
{
	struct wcn_pmu_consumer *consumer = pci_pwrctrl_get_data(provider);
	struct wcn_pmu *pmu;
	int r;

	if (!consumer || !consumer->pmu)
		return EINVAL;
	pmu = consumer->pmu;
	r = mutex_lock(&pmu->lock);
	if (r)
		return r;
	if (consumer->powered != on) {
		r = on ? pwrseq_enable(consumer->sequence) : pwrseq_disable(consumer->sequence);
		if (!r)
			consumer->powered = on;
	} else if (!on) {
		r = pwrseq_disable(consumer->sequence);
	}
	mutex_unlock(&pmu->lock);
	return r;
}

static int wcn_pmu_consumer_on(pci_pwrctrl_provider *provider)
{
	return wcn_pmu_consumer_power(provider, true);
}

static int wcn_pmu_consumer_off(pci_pwrctrl_provider *provider)
{
	return wcn_pmu_consumer_power(provider, false);
}

static const struct pci_pwrctrl_ops wcn_pmu_ops = {
	.power_on = wcn_pmu_consumer_on,
	.power_off = wcn_pmu_consumer_off,
};

/* As in Linux, a consumer's AON supply is an LDO in this PMU's regulators node. */
static bool wcn_pmu_supply_node(fdt tree, int pmu, int node)
{
	const fdt32_t *phandle;
	int length, supply;

	phandle = fdt_getprop(tree, node, "vddaon-supply", &length);
	if (!phandle || length != sizeof(*phandle))
		return false;
	supply = fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*phandle));
	if (supply < 0)
		return false;
	supply = fdt_parent_offset(tree, supply);
	return supply >= 0 && fdt_parent_offset(tree, supply) == pmu;
}

static bool wcn_pmu_legacy_node(fdt tree, int pmu, int node)
{
	const void *a, *b;
	int alen, blen;

	if (fdt_node_check_compatible(tree, node, "qcom,peach-bt"))
		return false;
	a = fdt_getprop(tree, pmu, "qcom,bt-en-gpio", &alen);
	b = fdt_getprop(tree, node, "qcom,bt-reset-gpio", &blen);
	if (!a || !b || alen < 12 || alen != blen || memcmp(a, b, alen))
		return false;
	a = fdt_getprop(tree, pmu, "vdd-wlan-aon-supply", &alen);
	b = fdt_getprop(tree, node, "qcom,bt-vdd-wlan-aon-supply", &blen);
	return a && b && alen == 4 && blen == 4 && !memcmp(a, b, 4);
}

static int wcn_pmu_bt_node(struct wcn_pmu *pmu)
{
	fdt tree = of_node_get_fdt(&pmu->dev->of);
	int found = -FDT_ERR_NOTFOUND;
	int node = -1;

	while ((node = fdt_node_offset_by_compatible(tree, node, "qcom,peach-bt")) >= 0) {
		if (!fdt_is_enabled(tree, node) ||
		    !wcn_pmu_legacy_node(tree, pmu->dev->of.node, node))
			continue;
		if (found >= 0)
			return -FDT_ERR_BADVALUE;
		found = node;
	}
	return found;
}

static int wcn_pmu_match(struct pwrseq_device *sequence, device *consumer)
{
	struct wcn_pmu *pmu = pwrseq_device_get_drvdata(sequence);
	fdt tree = of_node_get_fdt(&pmu->dev->of);

	return tree == of_node_get_fdt(&consumer->of) &&
		(wcn_pmu_supply_node(tree, pmu->dev->of.node, consumer->of.node) ||
		 (pmu->data->legacy && (consumer->of.node == pmu->dev->of.node ||
		  wcn_pmu_legacy_node(tree, pmu->dev->of.node, consumer->of.node))));
}

static int wcn_pmu_get_bt_gpio(struct wcn_pmu *pmu)
{
	fdt tree = of_node_get_fdt(&pmu->dev->of);
	int node;

	pmu->bt_enable = gpiod_get_optional(pmu->dev, "bt-enable", 0);
	if (pmu->bt_enable || (errno && errno != ENODEV))
		return pmu->bt_enable ? 0 : errno;
	if (pmu->data->legacy) {
		pmu->bt_enable = gpiod_get_optional(pmu->dev, "qcom,bt-en", 0);
		return pmu->bt_enable ? 0 : errno;
	}
	pmu->bt_enable = gpiod_get_optional(pmu->dev, "qcom,bt-reset", 0);
	if (pmu->bt_enable || (errno && errno != ENODEV))
		return pmu->bt_enable ? 0 : errno;
	for (node = fdt_next_node(tree, -1, NULL); node >= 0;
	     node = fdt_next_node(tree, node, NULL)) {
		of_node target = {.fdt = pmu->dev->of.fdt, .node = node};

		if (!fdt_is_enabled(tree, node) ||
		    !wcn_pmu_supply_node(tree, pmu->dev->of.node, node))
			continue;
		pmu->bt_enable = gpiod_get_optional_from_node(pmu->dev, &target,
							   "qcom,bt-reset", 0);
		if (pmu->bt_enable || (errno && errno != ENODEV))
			return pmu->bt_enable ? 0 : errno;
	}
	return 0;
}

static int wcn_pmu_register_consumers(struct wcn_pmu *pmu)
{
	fdt tree = of_node_get_fdt(&pmu->dev->of);
	int node, r;

	for (node = fdt_next_node(tree, -1, NULL); node >= 0;
	     node = fdt_next_node(tree, node, NULL)) {
		struct wcn_pmu_consumer *consumer;
		of_node target;
		device client = {0};
		const char *compatible;
		int length;

		compatible = fdt_getprop(tree, node, "compatible", &length);
		if (!fdt_is_enabled(tree, node) ||
		    !compatible || length < 4 || strncmp(compatible, "pci", 3) ||
		    !wcn_pmu_supply_node(tree, pmu->dev->of.node, node))
			continue;
		if (pmu->consumer_count == WCN_PMU_MAX_CONSUMERS)
			return E2BIG;
		consumer = &pmu->consumers[pmu->consumer_count];
		consumer->pmu = pmu;
		target = (of_node) {.fdt = pmu->dev->of.fdt, .node = node};
		client.of = target;
		consumer->sequence = pwrseq_get(&client, "wlan");
		if (!consumer->sequence)
			return errno;
		r = pci_pwrctrl_register(pmu->dev, &target, &wcn_pmu_ops, consumer,
					 &consumer->provider);
		if (r) {
			(void)pwrseq_put(consumer->sequence);
			consumer->sequence = NULL;
			return r;
		}
		pmu->consumer_count++;
	}
	return 0;
}

static int wcn_pmu_release(struct wcn_pmu *pmu)
{
	int r;

	while (pmu->consumer_count) {
		struct wcn_pmu_consumer *consumer = &pmu->consumers[pmu->consumer_count - 1];

		if (consumer->provider) {
			r = pci_pwrctrl_unregister(consumer->provider);
			if (r)
				return r;
			consumer->provider = NULL;
		}
		r = pwrseq_put(consumer->sequence);
		if (r)
			return r;
		consumer->sequence = NULL;
		pmu->consumer_count--;
	}
	if (pmu->sequence) {
		r = pwrseq_device_unregister(pmu->sequence);
		if (r)
			return r;
		pmu->sequence = NULL;
	}
	if (pmu->bt_enable) {
		if (pmu->bt_requested)
			gpiod_free(pmu->bt_enable);
		gpiod_put(pmu->bt_enable);
		pmu->bt_enable = NULL;
		pmu->bt_requested = false;
	}
	if (pmu->wlan_enable) {
		if (pmu->wlan_requested)
			gpiod_free(pmu->wlan_enable);
		gpiod_put(pmu->wlan_enable);
		pmu->wlan_enable = NULL;
		pmu->wlan_requested = false;
	}
	if (pmu->clock) {
		clk_put(pmu->clock);
		pmu->clock = NULL;
	}
	for (unsigned int i = 0; i < WCN_PMU_MAX_SUPPLIES; i++) {
		if (pmu->supplies[i])
			regulator_put(pmu->supplies[i]);
		pmu->supplies[i] = NULL;
	}
	return 0;
}

static int wcn_pmu_probe(device *dev)
{
	struct wcn_pmu *pmu = dev ? dev->data : NULL;
	struct pwrseq_config config;
	int r;

	if (!pmu || !dev->of.match || !dev->of.match->data)
		return EINVAL;
	memzero(pmu, sizeof(*pmu));
	pmu->dev = dev;
	pmu->data = dev->of.match->data;
	if (pmu->data->supply_count > WCN_PMU_MAX_SUPPLIES)
		return E2BIG;
	mutex_init(&pmu->lock, "qcom-wcn-pmu");
	r = pinctrl_apply_default(dev);
	if (r && r != ENOENT)
		return r;
	for (unsigned int i = 0; i < pmu->data->supply_count; i++) {
		pmu->supplies[i] = regulator_get_optional(dev, pmu->data->supplies[i]);
		if (!pmu->supplies[i] && errno != ENODEV) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
	}
	pmu->clock = clk_get_optional(dev, NULL);
	if (!pmu->clock && !errno && pmu->data->legacy) {
		int node = wcn_pmu_bt_node(pmu);
		of_node target = {.fdt = dev->of.fdt, .node = node};

		if (node < 0 && node != -FDT_ERR_NOTFOUND) {
			r = EINVAL;
			goto fail;
		}
		if (node >= 0)
			pmu->clock = clk_get_optional_from_node(dev, &target, "bt_rf_clk1");
	}
	if (!pmu->clock && errno) {
		r = errno;
		goto fail;
	}
	pmu->wlan_enable = gpiod_get_optional(dev, pmu->data->legacy ? "wlan-en" : "wlan-enable", 0);
	if (!pmu->wlan_enable && errno && errno != ENODEV) {
		r = errno;
		goto fail;
	}
	if (pmu->wlan_enable) {
		r = gpiod_request(pmu->wlan_enable, "qcom-wcn-wlan-enable");
		if (r)
			goto fail;
		pmu->wlan_requested = true;
		r = gpiod_direction_output(pmu->wlan_enable, false);
		if (r)
			goto fail;
	}
	r = wcn_pmu_get_bt_gpio(pmu);
	if (r)
		goto fail;
	if (pmu->bt_enable) {
		r = gpiod_request(pmu->bt_enable, "qcom-wcn-bt-enable");
		if (r)
			goto fail;
		pmu->bt_requested = true;
		r = gpiod_direction_output(pmu->bt_enable, false);
		if (r)
			goto fail;
	}
	config = (struct pwrseq_config) {
		.parent = dev, .drvdata = pmu, .match = wcn_pmu_match,
		.targets = wcn_targets,
	};
	pmu->sequence = pwrseq_device_register(&config);
	if (!pmu->sequence) {
		r = errno;
		goto fail;
	}
	r = wcn_pmu_register_consumers(pmu);
	if (r)
		goto fail;
	dev_info(dev, "WCN PMU powers %u PCI function%s%s", pmu->consumer_count,
		 pmu->consumer_count == 1 ? "" : "s", pmu->clock ? " with reference clock" : "");
	return 0;
fail:
	if (!wcn_pmu_release(pmu))
		return r;
	dev->remove_pending = true;
	dev->remove_detach_only = false;
	return r;
}

static int wcn_pmu_remove(device *dev)
{
	struct wcn_pmu *pmu = dev ? dev->data : NULL;
	int r;

	if (!pmu)
		return EINVAL;
	r = mutex_lock(&pmu->lock);
	if (r)
		return r;
	r = wcn_pmu_release(pmu);
	mutex_unlock(&pmu->lock);
	return r;
}

static const of_match wcn_pmu_matches[] = {
	{"qcom,wcn7850-pmu", &wcn7850_data},
	{"qcom,wcn7860-pmu", &wcn7860_data},
	{"qcom,cnss-peach", &wcn7860_legacy_data},
	{NULL, NULL},
};

static driver wcn_pmu_driver = {
	.id = "qcom-wcn-pmu",
	.name = "Qualcomm WCN PMU",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct wcn_pmu),
	.probe = wcn_pmu_probe,
	.remove = wcn_pmu_remove,
	.of = (of_match *)wcn_pmu_matches,
};

REGISTER_DRIVER(wcn_pmu_driver);
