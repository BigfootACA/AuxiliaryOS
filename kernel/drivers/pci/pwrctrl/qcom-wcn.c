// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (C) 2024 Linaro Ltd. */
/*
 * Qualcomm WCN PMU power sequencing for its PCI WLAN function, adapted from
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
#include <kernel/soc/clock.h>
#include <kernel/task/sync.h>

#define WCN_PMU_MAX_SUPPLIES  8U
#define WCN_PMU_MAX_CONSUMERS 4U

struct wcn_pmu_data {
	const char *const *supplies;
	unsigned int supply_count;
	unsigned int power_up_delay_ms;
};

struct wcn_pmu;

struct wcn_pmu_consumer {
	struct wcn_pmu *pmu;
	pci_pwrctrl_provider *provider;
	bool powered;
};

struct wcn_pmu {
	device *dev;
	const struct wcn_pmu_data *data;
	mutex lock;
	regulator *supplies[WCN_PMU_MAX_SUPPLIES];
	clk *clock;
	gpio_desc *wlan_enable;
	bool wlan_requested;
	unsigned int users;
	struct wcn_pmu_consumer consumers[WCN_PMU_MAX_CONSUMERS];
	unsigned int consumer_count;
};

static const char *const wcn7850_supplies[] = {
	"vdd", "vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8",
};

static const char *const wcn7860_supplies[] = {
	"vddio", "vddio1p2", "vddaon", "vdddig", "vddrfa1p2", "vddrfa1p8",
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

static void wcn_pmu_disable_inputs(struct wcn_pmu *pmu, unsigned int enabled)
{
	while (enabled)
		if (pmu->supplies[--enabled])
			(void)regulator_disable(pmu->supplies[enabled]);
}

static int wcn_pmu_power_on(struct wcn_pmu *pmu)
{
	unsigned int enabled = 0;
	int r;

	if (pmu->users) {
		pmu->users++;
		return 0;
	}
	for (; enabled < pmu->data->supply_count; enabled++) {
		if (!pmu->supplies[enabled])
			continue;
		r = regulator_enable(pmu->supplies[enabled]);
		if (r)
			goto supplies;
	}
	if (pmu->clock) {
		r = clk_prepare_enable(pmu->clock);
		if (r)
			goto supplies;
	}
	if (pmu->wlan_enable) {
		r = gpiod_set_value(pmu->wlan_enable, true);
		if (r)
			goto clock;
	}
	msleep(pmu->data->power_up_delay_ms);
	pmu->users = 1;
	return 0;
clock:
	if (pmu->clock)
		clk_disable_unprepare(pmu->clock);
supplies:
	wcn_pmu_disable_inputs(pmu, enabled);
	return r;
}

static int wcn_pmu_power_off(struct wcn_pmu *pmu)
{
	int r;

	if (!pmu->users)
		return EINVAL;
	if (--pmu->users)
		return 0;
	if (pmu->wlan_enable) {
		r = gpiod_set_value(pmu->wlan_enable, false);
		if (r) {
			pmu->users = 1;
			return r;
		}
	}
	if (pmu->clock)
		clk_disable_unprepare(pmu->clock);
	wcn_pmu_disable_inputs(pmu, pmu->data->supply_count);
	return 0;
}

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
		r = on ? wcn_pmu_power_on(pmu) : wcn_pmu_power_off(pmu);
		if (!r)
			consumer->powered = on;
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
static bool wcn_pmu_consumer_node(fdt tree, int pmu, int node)
{
	const fdt32_t *phandle;
	const char *compatible;
	int length, supply;

	compatible = fdt_getprop(tree, node, "compatible", &length);
	if (!compatible || length < 4 || strncmp(compatible, "pci", 3))
		return false;
	phandle = fdt_getprop(tree, node, "vddaon-supply", &length);
	if (!phandle || length != sizeof(*phandle))
		return false;
	supply = fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*phandle));
	if (supply < 0)
		return false;
	supply = fdt_parent_offset(tree, supply);
	return supply >= 0 && fdt_parent_offset(tree, supply) == pmu;
}

static int wcn_pmu_register_consumers(struct wcn_pmu *pmu)
{
	fdt tree = of_node_get_fdt(&pmu->dev->of);
	int node, r;

	for (node = fdt_next_node(tree, -1, NULL); node >= 0;
	     node = fdt_next_node(tree, node, NULL)) {
		struct wcn_pmu_consumer *consumer;
		of_node target;

		if (!fdt_is_enabled(tree, node) ||
		    !wcn_pmu_consumer_node(tree, pmu->dev->of.node, node))
			continue;
		if (pmu->consumer_count == WCN_PMU_MAX_CONSUMERS)
			return E2BIG;
		consumer = &pmu->consumers[pmu->consumer_count];
		consumer->pmu = pmu;
		target = (of_node) {.fdt = pmu->dev->of.fdt, .node = node};
		r = pci_pwrctrl_register(pmu->dev, &target, &wcn_pmu_ops, consumer,
					 &consumer->provider);
		if (r)
			return r;
		pmu->consumer_count++;
	}
	return 0;
}

static int wcn_pmu_release(struct wcn_pmu *pmu)
{
	int r;

	while (pmu->consumer_count) {
		struct wcn_pmu_consumer *consumer = &pmu->consumers[pmu->consumer_count - 1];

		r = pci_pwrctrl_unregister(consumer->provider);
		if (r)
			return r;
		consumer->provider = NULL;
		pmu->consumer_count--;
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
	if (!pmu->clock && errno) {
		r = errno;
		goto fail;
	}
	pmu->wlan_enable = gpiod_get_optional(dev, "wlan-enable", 0);
	if (!pmu->wlan_enable && errno) {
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
	r = pmu->users ? EBUSY : wcn_pmu_release(pmu);
	mutex_unlock(&pmu->lock);
	return r;
}

static const of_match wcn_pmu_matches[] = {
	{"qcom,wcn7850-pmu", &wcn7850_data},
	{"qcom,wcn7860-pmu", &wcn7860_data},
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
