// SPDX-License-Identifier: LGPL-3.0-or-later
/* A DSI host waits for, or fails with, the Novatek VIS nodes in front of its panel. */
#define TAG "novatek-vis-test"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/fdt.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/connections/gpio.h>
#include <kernel/connections/spi.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/bridge/novatek-vis.h"

#define VIS_LINES 3U

enum { PH_GPIO = 1, PH_GPIO_LATE, PH_GPIO_BAD, PH_VIS0, PH_VIS1 };

struct vis_chip {
	gpio_chip chip;
	device dev;
	bool value[VIS_LINES], output[VIS_LINES];
	int output_error;
};

struct vis_fixture {
	uint64_t storage[1024];
	fdt tree;
	device controller_dev;
	spi_controller controller;
	of_node controller_node;
	spi_device vis[2];
	struct vis_chip gpio, bad;
	of_node named, other, unnamed, bare;
};

static struct vis_fixture *retained;
static unsigned int passed, failed;

static int info_diagnostic_record(const log_record_info *record, void *data)
{
	bool *found = data;

	if (record->level < LOG_DEBUG &&
	    (strstr(record->message, "analog bypass already active (vsel=") ||
	     strstr(record->message, "analog bypass rails (init vsel=")))
		*found = true;
	return 0;
}

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int line_get(gpio_chip *chip, unsigned int offset)
{
	struct vis_chip *c = gpiochip_get_data(chip);

	return offset < VIS_LINES ? c->value[offset] : 0;
}

static int line_set(gpio_chip *chip, unsigned int offset, bool value)
{
	struct vis_chip *c = gpiochip_get_data(chip);

	if (offset >= VIS_LINES)
		return EINVAL;
	if (c->output_error)
		return c->output_error;
	c->value[offset] = value;
	c->output[offset] = true;
	return 0;
}

static int line_input(gpio_chip *chip, unsigned int offset)
{
	struct vis_chip *c = gpiochip_get_data(chip);

	if (offset < VIS_LINES)
		c->output[offset] = false;
	return 0;
}

static int line_direction(gpio_chip *chip, unsigned int offset)
{
	struct vis_chip *c = gpiochip_get_data(chip);

	return offset < VIS_LINES && c->output[offset] ? GPIO_DIRECTION_OUTPUT : GPIO_DIRECTION_INPUT;
}

static const gpio_ops line_ops = {
	.get_direction = line_direction, .direction_input = line_input,
	.direction_output = line_set, .get = line_get, .set = line_set,
};

static int transfer_one(spi_controller *ctlr, spi_device *spi, spi_transfer *transfer)
{
	(void)ctlr, (void)spi, (void)transfer;
	return 0;
}

static const spi_controller_ops controller_ops = { .transfer_one = transfer_one };

static int add_chip(struct vis_fixture *f, struct vis_chip *c, const char *path, const char *id)
{
	c->dev.status = DEVICE_STARTED;
	strlcpy(c->dev.id, id, sizeof(c->dev.id));
	c->dev.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, path) };
	c->chip = (gpio_chip) {
		.label = id, .dev = &c->dev, .of_fdt = f->tree, .of_node = c->dev.of.node,
		.of_node_valid = true, .ops = &line_ops, .driver_data = c, .ngpio = VIS_LINES, .base = -1,
	};
	return gpiochip_add(&c->chip);
}

static int gpio_node(fdt tree, const char *name, uint32_t phandle)
{
	int node = fdt_add_subnode(tree, 0, name);

	if (node < 0 || fdt_setprop(tree, node, "gpio-controller", NULL, 0) ||
	    fdt_setprop_u32(tree, node, "#gpio-cells", 2) || fdt_setprop_u32(tree, node, "phandle", phandle))
		return EIO;
	return 0;
}

/* vsel, always08 and always18 on lines 0-2 of one GPIO controller. */
static int vis_node(fdt tree, int spi, const char *name, uint32_t reg, uint32_t phandle, uint32_t gpio)
{
	static const char *const props[] = { "nvt,vsel-gpios", "nvt,always08-gpios", "nvt,always18-gpios" };
	int node = fdt_add_subnode(tree, spi, name);

	if (node < 0 || fdt_setprop_string(tree, node, "compatible", "novatek,vis-display") ||
	    fdt_setprop_u32(tree, node, "reg", reg) || fdt_setprop_u32(tree, node, "phandle", phandle))
		return EIO;
	for (unsigned int i = 0; i < ARRAY_SIZE(props); i++) {
		const fdt32_t cells[] = { cpu_to_fdt32(gpio), cpu_to_fdt32(i), cpu_to_fdt32(0) };

		if (fdt_setprop(tree, node, props[i], cells, sizeof(cells)))
			return EIO;
	}
	return 0;
}

/* VIS nodes that never probe: one disabled, one on a disabled controller. */
static int off_vis(fdt tree)
{
	int spi = fdt_path_offset(tree, "/spi"), node, off;

	node = fdt_add_subnode(tree, spi, "vis@2");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible", "novatek,vis-display") ||
	    fdt_setprop_u32(tree, node, "reg", 2) || fdt_setprop_string(tree, node, "status", "disabled"))
		return EIO;
	off = fdt_add_subnode(tree, 0, "spi-off");
	if (off < 0 || fdt_setprop_string(tree, off, "status", "disabled") ||
	    fdt_setprop_u32(tree, off, "#address-cells", 1) || fdt_setprop_u32(tree, off, "#size-cells", 0))
		return EIO;
	node = fdt_add_subnode(tree, off, "vis@0");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible", "novatek,vis-display") ||
	    fdt_setprop_u32(tree, node, "reg", 0))
		return EIO;
	return 0;
}

/* A DSI host with a panel child; the link names a VIS node from the host or the panel. */
static int host_node(fdt tree, const char *name, bool panel, uint32_t vis, bool from_panel)
{
	int node = fdt_add_subnode(tree, 0, name), child = -1, opp;

	if (node < 0 || fdt_setprop_string(tree, node, "compatible", "qcom,mdss-dsi-ctrl"))
		return EIO;
	opp = fdt_add_subnode(tree, node, "opp-table");
	if (opp < 0 || fdt_setprop_string(tree, opp, "compatible", "operating-points-v2"))
		return EIO;
	if (panel) {
		child = fdt_add_subnode(tree, node, "panel@0");
		if (child < 0 || fdt_setprop_string(tree, child, "compatible", "test,dsi-panel") ||
		    fdt_setprop_u32(tree, child, "reg", 0))
			return EIO;
	}
	if (vis && fdt_setprop_u32(tree, from_panel ? child : node, "novatek,vis", vis))
		return EIO;
	return 0;
}

static int fixture_tree(struct vis_fixture *f)
{
	fdt tree = f->storage;
	int spi;

	f->tree = tree;
	if (fdt_create_empty_tree(tree, sizeof(f->storage)) || gpio_node(tree, "gpio", PH_GPIO) ||
	    gpio_node(tree, "gpio-late", PH_GPIO_LATE) || gpio_node(tree, "gpio-bad", PH_GPIO_BAD))
		return EIO;
	spi = fdt_add_subnode(tree, 0, "spi");
	if (spi < 0 || fdt_setprop_u32(tree, spi, "#address-cells", 1) || fdt_setprop_u32(tree, spi, "#size-cells", 0))
		return EIO;
	if (vis_node(tree, spi, "vis@0", 0, PH_VIS0, PH_GPIO_LATE) ||
	    vis_node(tree, fdt_path_offset(tree, "/spi"), "vis@1", 1, PH_VIS1, PH_GPIO_LATE) ||
	    host_node(tree, "dsi-named", true, PH_VIS0, true) ||
	    host_node(tree, "dsi-other", true, PH_VIS1, false) ||
	    host_node(tree, "dsi-unnamed", true, 0, false) ||
	    host_node(tree, "dsi-bare", false, 0, false) || off_vis(tree))
		return EIO;
	f->named = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(tree, "/dsi-named") };
	f->other = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(tree, "/dsi-other") };
	f->unnamed = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(tree, "/dsi-unnamed") };
	f->bare = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(tree, "/dsi-bare") };
	return 0;
}

static void vis_device(struct vis_fixture *f, unsigned int index)
{
	spi_device *spi = &f->vis[index];

	*spi = (spi_device) {
		.controller = &f->controller, .chip_select = index, .max_speed_hz = 1000000,
		.of_node = { .fdt = &f->tree,
			     .node = fdt_path_offset(f->tree, index ? "/spi/vis@1" : "/spi/vis@0") },
	};
	strlcpy(spi->name, "novatek,vis-display", sizeof(spi->name));
}

/* Points one VIS node's rails at another GPIO controller and probes it again. */
static int reprobe(struct vis_fixture *f, unsigned int index, uint32_t gpio)
{
	int node = fdt_path_offset(f->tree, index ? "/spi/vis@1" : "/spi/vis@0"), r;

	for (unsigned int i = 0; i < 3; i++) {
		static const char *const props[] = { "nvt,vsel-gpios", "nvt,always08-gpios", "nvt,always18-gpios" };
		const fdt32_t cells[] = { cpu_to_fdt32(gpio), cpu_to_fdt32(i), cpu_to_fdt32(0) };

		if (fdt_setprop_inplace(f->tree, node, props[i], cells, sizeof(cells)))
			return EIO;
	}
	if (f->vis[index].registered && (r = spi_unregister_device(&f->vis[index])) != 0)
		return r;
	vis_device(f, index);
	return spi_register_device(&f->vis[index]);
}

static void gate_cases(struct vis_fixture *f)
{
	int r;

	check(novatek_vis_dsi_gate(&f->named, NULL) == EPROBE_DEFER &&
	      novatek_vis_dsi_gate(&f->other, NULL) == EPROBE_DEFER,
	      "a host waits for an enabled VIS node it names before that node probes");
	check(novatek_vis_dsi_gate(&f->unnamed, NULL) == EPROBE_DEFER,
	      "a host tied to every VIS waits before any VIS probes");
	check(!novatek_vis_dsi_gate(&f->bare, NULL),
	      "an OPP table without a panel or named VIS never makes a host wait");
	r = reprobe(f, 0, PH_GPIO);
	check(!r && f->vis[0].driver && !novatek_vis_dsi_gate(&f->named, NULL) &&
	      novatek_vis_dsi_gate(&f->unnamed, NULL) == EPROBE_DEFER,
	      "a host tied to every VIS waits for one that has not probed yet");
	/* Back to rails off, as the cold power-on below expects them. */
	memset(f->gpio.value, 0, sizeof(f->gpio.value));
	memset(f->gpio.output, 0, sizeof(f->gpio.output));
	r = reprobe(f, 0, PH_GPIO_LATE);
	if (!r)
		r = reprobe(f, 1, PH_GPIO_LATE);
	check(!r && !f->vis[0].driver && !f->vis[1].driver &&
	      novatek_vis_dsi_gate(&f->named, NULL) == EPROBE_DEFER &&
	      novatek_vis_dsi_gate(&f->unnamed, NULL) == EPROBE_DEFER,
	      "VIS probes waiting for their rail GPIOs keep their hosts deferred");
	r = reprobe(f, 0, PH_GPIO);
	check(!r && f->vis[0].driver && f->gpio.value[0] && f->gpio.value[1] && f->gpio.value[2],
	      "the first VIS powers its analog bypass rails");
	check(!novatek_vis_dsi_gate(&f->named, NULL) &&
	      novatek_vis_dsi_gate(&f->other, NULL) == EPROBE_DEFER,
	      "a ready VIS releases only the host that names it");
	check(novatek_vis_dsi_gate(&f->unnamed, NULL) == EPROBE_DEFER,
	      "a host tied to every VIS still waits for the second one");
	f->bad.output_error = EIO;
	r = reprobe(f, 1, PH_GPIO_BAD);
	check(!r && !f->vis[1].driver && novatek_vis_dsi_gate(&f->other, NULL) == EIO,
	      "a failed VIS fails the host that names it with its error");
	check(novatek_vis_dsi_gate(&f->unnamed, NULL) == EIO,
	      "a failed VIS fails a host tied to every VIS instead of reporting ready");
	check(!novatek_vis_dsi_gate(&f->named, NULL) && !novatek_vis_dsi_gate(&f->bare, NULL),
	      "a failed VIS leaves hosts in front of other VIS nodes alone");
	f->bad.output_error = 0;
	r = reprobe(f, 1, PH_GPIO_BAD);
	check(!r && f->vis[1].driver && !novatek_vis_dsi_gate(&f->other, NULL) &&
	      !novatek_vis_dsi_gate(&f->unnamed, NULL),
	      "a VIS that probes again after a failure releases its hosts");
	r = spi_unregister_device(&f->vis[0]);
	check(!r && novatek_vis_dsi_gate(&f->named, NULL) == EPROBE_DEFER &&
	      !novatek_vis_dsi_gate(&f->other, NULL),
	      "removing one VIS holds back only its own hosts");
}

static int novatek_vis_selftest(void)
{
	struct vis_fixture *f;
	log_state state;
	size_t count, lost;
	bool info_diagnostics = false;
	int r, cleanup = 0, log_r;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	log_state_get(&state);
	r = fixture_tree(f);
	if (!r)
		r = add_chip(f, &f->gpio, "/gpio", "vis-test-gpio");
	if (!r)
		r = add_chip(f, &f->bad, "/gpio-bad", "vis-test-gpio-bad");
	if (r)
		goto out;
	strlcpy(f->controller_dev.id, "vis-test-spi", sizeof(f->controller_dev.id));
	f->controller_dev.status = DEVICE_STARTED;
	f->controller = (spi_controller) {
		.bus_num = -1, .num_chipselect = 2, .ops = &controller_ops, .dev = &f->controller_dev,
		.mode_bits = SPI_MODE_MASK,
	};
	strlcpy(f->controller.name, "vis-test-spi", sizeof(f->controller.name));
	r = spi_register_controller(&f->controller);
	if (r)
		goto out;
	gate_cases(f);
	log_r = log_records_after(state.next_sequence - 1, true, 256,
				  info_diagnostic_record, &info_diagnostics, &count, &lost, NULL);
	check(!log_r && !lost && !info_diagnostics, "raw VIS GPIO diagnostics stay below INFO");
	for (unsigned int i = 0; i < 2 && !cleanup; i++)
		if (f->vis[i].registered)
			cleanup = spi_unregister_device(&f->vis[i]);
	if (!cleanup)
		cleanup = spi_unregister_controller(&f->controller);
out:
	if (!cleanup && f->bad.chip.registered)
		cleanup = gpiochip_remove(&f->bad.chip);
	if (!cleanup && f->gpio.chip.registered)
		cleanup = gpiochip_remove(&f->gpio.chip);
	check(!cleanup, "retire the VIS fixture");
	if (cleanup)
		retained = f;
	else
		free(f);
	log_info("Novatek VIS gate self test done: %u passed, %u failed", passed, failed);
	return r ? r : cleanup ? cleanup : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(novatek_vis, "novatek-vis", "Novatek VIS per-node DSI gate",
			 novatek_vis_selftest, SELFTEST_DEFAULT);
