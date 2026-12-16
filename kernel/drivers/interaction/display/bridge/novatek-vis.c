/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Novatek VIS display co-processor Analog Bypass bridge support. */

#define TAG "novatek-vis"
#include "novatek-vis.h"
#include <defines.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/driver.h>
#include <kernel/core/fdt.h>
#include <kernel/core/initdata.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/of-match.h>
#include <kernel/core/spinlock.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/pinctrl.h>
#include <kernel/connections/spi.h>
#include <kernel/soc/clock.h>

enum novatek_vis_state {
	NOVATEK_VIS_PENDING = 0,
	NOVATEK_VIS_READY = 1,
	NOVATEK_VIS_FAILED = 2,
};

enum novatek_vis_gpio {
	VIS_GPIO_VSEL,
	VIS_GPIO_ALWAYS08,
	VIS_GPIO_ALWAYS18,
	VIS_GPIO_RESET_N,
	VIS_GPIO_XTAL_EN,
	VIS_GPIO_COUNT,
};

struct vis_gpio_spec {
	const char *prop;
	const char *label;
};

static const struct vis_gpio_spec vis_gpio_specs[VIS_GPIO_COUNT] = {
	[VIS_GPIO_VSEL]     = { "nvt,vsel",     "novatek-vis-vsel" },
	[VIS_GPIO_ALWAYS08] = { "nvt,always08", "novatek-vis-0p8" },
	[VIS_GPIO_ALWAYS18] = { "nvt,always18", "novatek-vis-1p8" },
	[VIS_GPIO_RESET_N]  = { "nvt,resetN",   "novatek-vis-reset" },
	[VIS_GPIO_XTAL_EN]  = { "nvt,xtalEN",   "novatek-vis-xtal" },
};

typedef struct novatek_vis {
	spi_device *spi;
	device *dev;
	clk *mclk;
	gpio_desc *gpios[VIS_GPIO_COUNT];
} novatek_vis;

/* What the last probe of one VIS node did, kept per node across retries. */
typedef struct vis_record {
	struct vis_record *next;
	fdt tree;
	int node;
	int state;
	int error;
} vis_record;

static vis_record *vis_records;
static spinlock vis_records_lock;

static vis_record *vis_find_locked(fdt tree, int node)
{
	for (vis_record *record = vis_records; record; record = record->next)
		if (record->tree == tree && record->node == node)
			return record;
	return NULL;
}

static int vis_set_state(of_node *node, int state, int error)
{
	fdt tree = of_node_get_fdt(node);
	vis_record *record, *fresh = NULL;

	if (!tree)
		return EINVAL;
	spinlock_lock(&vis_records_lock);
	record = vis_find_locked(tree, node->node);
	spinlock_unlock(&vis_records_lock);
	if (!record && !(fresh = zalloc(sizeof(*fresh))))
		return ENOMEM;
	spinlock_lock(&vis_records_lock);
	record = vis_find_locked(tree, node->node);
	if (!record && fresh) {
		*fresh = (vis_record) { .next = vis_records, .tree = tree, .node = node->node };
		vis_records = record = fresh;
		fresh = NULL;
	}
	record->state = state;
	record->error = error;
	spinlock_unlock(&vis_records_lock);
	free(fresh);
	return 0;
}

/* 0 once ready, EPROBE_DEFER while pending, else the error its probe failed with. */
static int vis_record_result(const vis_record *record)
{
	if (!record || record->state == NOVATEK_VIS_PENDING)
		return EPROBE_DEFER;
	return record->state == NOVATEK_VIS_FAILED ? record->error : 0;
}

/* A failure outranks waiting, which outranks ready. */
static int vis_worse(int a, int b)
{
	if (a && a != EPROBE_DEFER)
		return a;
	if (b && b != EPROBE_DEFER)
		return b;
	return a ?: b;
}

static bool vis_node_required(of_node *vis)
{
	of_node parent;

	if (!of_is_compatible(vis, "novatek,vis-display") || !of_is_enabled(vis))
		return false;
	/* One on a disabled SPI controller never probes. */
	parent = *vis;
	parent.node = fdt_parent_offset(of_node_get_fdt(vis), vis->node);
	return parent.node < 0 || of_is_enabled(&parent);
}

/* The VIS nodes one DT node names; *named counts them. */
static int vis_named_gate(of_node *owner, unsigned int *named)
{
	of_phandle_args args;
	int count, r = 0;

	/* Each entry is a bare phandle. */
	count = of_count_u32(owner, "novatek,vis");
	for (int i = 0; i < count; i++) {
		vis_record *record;

		if (of_parse_phandle_with_fixed_args(owner, "novatek,vis", 0, i, &args))
			return EINVAL;
		(*named)++;
		if (!vis_node_required(&args.node))
			continue;
		spinlock_lock(&vis_records_lock);
		record = vis_find_locked(of_node_get_fdt(&args.node), args.node.node);
		r = vis_worse(r, vis_record_result(record));
		spinlock_unlock(&vis_records_lock);
	}
	return r;
}

/* Every VIS node of the tree that will probe, whether or not it has yet. */
static int vis_all_gate(of_node *host)
{
	fdt tree = of_node_get_fdt(host);
	of_node vis = *host;
	int r = 0;

	for (vis.node = fdt_node_offset_by_compatible(tree, -1, "novatek,vis-display"); vis.node >= 0;
	     vis.node = fdt_node_offset_by_compatible(tree, vis.node, "novatek,vis-display")) {
		if (!vis_node_required(&vis))
			continue;
		spinlock_lock(&vis_records_lock);
		r = vis_worse(r, vis_record_result(vis_find_locked(tree, vis.node)));
		spinlock_unlock(&vis_records_lock);
	}
	return r;
}

/* Find the panel connected to the DSI host, before falling back to DSI children. */
static bool vis_panel_child(of_node *host, of_node *panel)
{
	fdt tree = of_node_get_fdt(host);
	of_node endpoint, previous, remote;
	bool have_previous = false;
	int child;

	if (!tree)
		return false;
	while (of_graph_get_next_endpoint(host, have_previous ? &previous : NULL, &endpoint) == 0) {
		fdt remote_tree;

		previous = endpoint;
		have_previous = true;
		if (of_graph_get_remote_port_parent(&endpoint, &remote) != 0 ||
		    !of_is_enabled(&remote) || of_is_compatible(&remote, "operating-points-v2"))
			continue;
		if (!(remote_tree = of_node_get_fdt(&remote)) ||
		    !fdt_getprop(remote_tree, remote.node, "compatible", NULL))
			continue;
		*panel = remote;
		return true;
	}
	fdt_for_each_subnode(child, tree, host->node) {
		of_node candidate = *host;

		candidate.node = child;
		/* DSI peripheral nodes have reg; an OPP table is not a panel device. */
		if (!fdt_getprop(tree, child, "compatible", NULL) ||
		    !fdt_getprop(tree, child, "reg", NULL) || !fdt_is_enabled(tree, child) ||
		    of_is_compatible(&candidate, "operating-points-v2"))
			continue;
		*panel = candidate;
		return true;
	}
	return false;
}

/*
 * A VIS co-processor powers the panel behind a DSI host.
 *
 * Binding (proposed, not yet settled): the DSI host node, or its panel
 * child, may carry "novatek,vis = <&vis0 ...>", bare phandles to the
 * "novatek,vis-display" SPI nodes in front of it; the host then waits only
 * for those. A DT that names none (the downstream one) ties every enabled
 * "novatek,vis-display" node on an enabled controller to each host that
 * drives a panel, probed or not. A missing or pending VIS defers the host,
 * a failed one fails it with its error. A host with no panel never waits.
 */
int novatek_vis_dsi_gate(of_node *host, of_node *panel)
{
	of_node child;
	unsigned int named = 0;
	fdt tree;
	int r;

	if (!host || !(tree = of_node_get_fdt(host)))
		return 0;
	if (!panel && vis_panel_child(host, &child))
		panel = &child;
	r = vis_named_gate(host, &named);
	if (panel)
		r = vis_worse(r, vis_named_gate(panel, &named));
	if (named || !panel)
		return r;
	return vis_worse(r, vis_all_gate(host));
}

static int vis_get_gpio(device *dev, of_node *node, const char *prop,
			const char *label, gpio_desc **out)
{
	gpio_desc *desc;
	int r;

	*out = NULL;
	errno = 0;
	desc = gpiod_get_optional_from_node(dev, node, prop, GPIO_ACTIVE_HIGH);
	if (!desc)
		return (errno == ENOENT || errno == ENODEV) ? 0 : (errno ?: EPROBE_DEFER);
	r = gpiod_request(desc, label);
	if (r) {
		gpiod_put(desc);
		return r;
	}
	*out = desc;
	return 0;
}

static int vis_get_val(gpio_desc *desc)
{
	return desc ? gpiod_get_value(desc) : -1;
}

static int vis_set_gpio(gpio_desc *desc, bool high)
{
	return desc ? gpiod_direction_output(desc, high) : 0;
}

static void vis_cleanup(novatek_vis *vis)
{
	if (!vis)
		return;
	for (unsigned i = 0; i < VIS_GPIO_COUNT; i++) {
		if (vis->gpios[i]) {
			gpiod_put(vis->gpios[i]);
			vis->gpios[i] = NULL;
		}
	}
	if (vis->mclk) {
		clk_put(vis->mclk);
		vis->mclk = NULL;
	}
	free(vis);
}

/**
 * novatek_vis_probe - Power the Novatek VIS co-processor for Analog Bypass.
 *
 * Reads the initial rail and control GPIO levels first: if Analog Bypass is
 * already active (all three rails high, resetN/xtalEN low) nothing is disturbed;
 * if any rail/control is up in active mode, runs vis_gpio_power_off() first
 * before executing the cold Analog Bypass power-on sequence.
 */
static int novatek_vis_probe(spi_device *spi, const spi_device_id *id)
{
	novatek_vis *vis;
	device *dev;
	int v_vsel, v_0p8, v_1p8, v_rst, v_xtal;
	bool rails_on, ctrl_idle, any_on;
	int r;

	(void)id;
	if (!spi || !spi->controller || !spi->controller->dev ||
	    !of_node_get_fdt(&spi->of_node) || spi->of_node.node < 0)
		return EINVAL;
	dev = spi->controller->dev;
	/* Hosts in front of this node wait from the first attempt on. */
	if ((r = vis_set_state(&spi->of_node, NOVATEK_VIS_PENDING, 0)) != 0)
		return r;
	vis = calloc(1, sizeof(*vis));
	if (!vis) {
		(void)vis_set_state(&spi->of_node, NOVATEK_VIS_FAILED, ENOMEM);
		return ENOMEM;
	}
	vis->spi = spi;
	vis->dev = dev;

	/* mclk (RPMH_DIV_CLK1 on SM8750) is optional and unneeded for Analog Bypass. */
	errno = 0;
	vis->mclk = clk_get_optional_from_node(dev, &spi->of_node, "mclk");
	if (!vis->mclk && errno == EPROBE_DEFER) {
		r = EPROBE_DEFER;
		goto fail;
	}

	for (unsigned i = 0; i < VIS_GPIO_COUNT; i++) {
		r = vis_get_gpio(dev, &spi->of_node, vis_gpio_specs[i].prop,
				 vis_gpio_specs[i].label, &vis->gpios[i]);
		if (r)
			goto fail;
	}

	v_vsel = vis_get_val(vis->gpios[VIS_GPIO_VSEL]);
	v_0p8  = vis_get_val(vis->gpios[VIS_GPIO_ALWAYS08]);
	v_1p8  = vis_get_val(vis->gpios[VIS_GPIO_ALWAYS18]);
	v_rst  = vis_get_val(vis->gpios[VIS_GPIO_RESET_N]);
	v_xtal = vis_get_val(vis->gpios[VIS_GPIO_XTAL_EN]);
	rails_on  = (v_vsel == 1 && v_0p8 == 1 && v_1p8 == 1);
	ctrl_idle = (v_rst <= 0 && v_xtal <= 0);
	any_on    = (v_vsel > 0 || v_0p8 > 0 || v_1p8 > 0 || v_rst > 0 || v_xtal > 0);

	if (rails_on && ctrl_idle) {
		dev_info(dev, "novatek,vis-display: analog bypass already active (vsel=%d 0p8=%d 1p8=%d rst=%d xtal=%d)",
			 v_vsel, v_0p8, v_1p8, v_rst, v_xtal);
	} else {
		if (any_on) {
			if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_RESET_N], false)) != 0)
				goto fail;
			msleep(10);
			r = pinctrl_select_state_from_node(dev, &spi->of_node, "sleep");
			if (r && r != ENOENT && r != ENODEV)
				goto fail;
			if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_XTAL_EN], false)) != 0 ||
			    (r = vis_set_gpio(vis->gpios[VIS_GPIO_ALWAYS18], false)) != 0)
				goto fail;
			msleep(10);
			if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_VSEL], false)) != 0 ||
			    (r = vis_set_gpio(vis->gpios[VIS_GPIO_ALWAYS08], false)) != 0)
				goto fail;
			msleep(10);
		} else {
			r = pinctrl_select_state_from_node(dev, &spi->of_node, "sleep");
			if (r && r != ENOENT && r != ENODEV)
				goto fail;
			if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_RESET_N], false)) != 0 ||
			    (r = vis_set_gpio(vis->gpios[VIS_GPIO_XTAL_EN], false)) != 0)
				goto fail;
		}

		if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_VSEL], true)) != 0 ||
		    (r = vis_set_gpio(vis->gpios[VIS_GPIO_ALWAYS08], true)) != 0)
			goto fail;
		msleep(5);
		if ((r = vis_set_gpio(vis->gpios[VIS_GPIO_ALWAYS18], true)) != 0)
			goto fail;
		msleep(11);

		dev_info(dev, "novatek,vis-display: %s analog bypass rails (init vsel=%d 0p8=%d 1p8=%d rst=%d xtal=%d)",
			 any_on ? "power-cycled" : "enabled",
			 v_vsel, v_0p8, v_1p8, v_rst, v_xtal);
	}

	spi->data = vis;
	(void)vis_set_state(&spi->of_node, NOVATEK_VIS_READY, 0);
	return 0;

fail:
	if (r != EPROBE_DEFER) {
		(void)vis_set_state(&spi->of_node, NOVATEK_VIS_FAILED, r);
		dev_err(dev, "novatek,vis-display: bypass power-on failed: %s", strerror(r));
	}
	vis_cleanup(vis);
	return r;
}

static int novatek_vis_remove(spi_device *spi)
{
	novatek_vis *vis = spi ? spi->data : NULL;

	if (spi) {
		spi->data = NULL;
		(void)vis_set_state(&spi->of_node, NOVATEK_VIS_PENDING, 0);
	}
	vis_cleanup(vis);
	return 0;
}

static const of_match novatek_vis_of_matches[] = {
	{ .compatible = "novatek,vis-display" },
	{}
};

static spi_driver novatek_vis_driver = {
	.name = "novatek-vis",
	.of_match_table = novatek_vis_of_matches,
	.probe = novatek_vis_probe,
	.remove = novatek_vis_remove,
};

static void novatek_vis_init(void)
{
	int r;

	spinlock_init(&vis_records_lock);
	r = spi_register_driver(&novatek_vis_driver);
	if (r && r != EEXIST)
		log_warn("failed to register novatek-vis SPI driver: %s", strerror(r));
}

KERNEL_CONSTRUCTOR(novatek_vis_init);
