// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dsi-panel-reference-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <kernel/core/of.h>

#define DISPLAY_PATH "/soc/qcom,dsi-display-primary"
#define CONTROLLER_PHANDLE 1U
#define DEFAULT_PANEL_PHANDLE 3U
#define EXPLICIT_PANEL_PHANDLE 4U

struct reference_fixture {
	uint32_t storage[2048];
	fdt tree;
	device dev;
	qcom_dsi host;
};

struct reference_case {
	const char *name;
	int explicit_length, default_length;
	uint32_t explicit_phandle, default_phandle;
	int error;
	uint32_t selected;
	bool active;
};

static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

/* Single-link RGB888 timing@0 subset from dsi-panel-sim-cmd.dtsi. */
static int add_panel(fdt tree, int parent, const char *name, uint32_t phandle)
{
	static const struct {
		const char *name;
		uint32_t value;
	} timing[] = {
		{ "qcom,mdss-dsi-panel-width", 1440 },
		{ "qcom,mdss-dsi-panel-height", 2560 },
		{ "qcom,mdss-dsi-h-front-porch", 120 },
		{ "qcom,mdss-dsi-h-back-porch", 100 },
		{ "qcom,mdss-dsi-h-pulse-width", 40 },
		{ "qcom,mdss-dsi-v-front-porch", 100 },
		{ "qcom,mdss-dsi-v-back-porch", 100 },
		{ "qcom,mdss-dsi-v-pulse-width", 40 },
		{ "qcom,mdss-dsi-panel-framerate", 60 },
	};
	int panel, timings, node;

	panel = fdt_add_subnode(tree, parent, name);
	if (panel < 0 || fdt_setprop_u32(tree, panel, "phandle", phandle) ||
	    fdt_setprop_string(tree, panel, "qcom,mdss-dsi-panel-type", "dsi_cmd_mode") ||
	    fdt_setprop_u32(tree, panel, "qcom,mdss-dsi-bpp", 24))
		return EIO;
	timings = fdt_add_subnode(tree, panel, "qcom,mdss-dsi-display-timings");
	if (timings < 0)
		return EIO;
	node = fdt_add_subnode(tree, timings, "timing@0");
	if (node < 0)
		return EIO;
	for (unsigned int i = 0; i < ARRAY_SIZE(timing); i++)
		if (fdt_setprop_u32(tree, node, timing[i].name, timing[i].value))
			return EIO;
	return 0;
}

static int set_reference(fdt tree, const char *property, int length, uint32_t phandle)
{
	fdt32_t data[] = { cpu_to_fdt32(phandle), cpu_to_fdt32(phandle) };
	int display = of_path_offset(tree, DISPLAY_PATH);

	if (length < 0)
		return 0;
	return fdt_setprop(tree, display, property, data, length) ? EIO : 0;
}

static int build_fixture(struct reference_fixture *f, const struct reference_case *c)
{
	fdt tree = f->storage;
	int soc, mdp, node;

	f->tree = tree;
	if (fdt_create_empty_tree(tree, sizeof(f->storage)))
		return EIO;
	soc = fdt_add_subnode(tree, 0, "soc");
	if (soc < 0)
		return EIO;
	node = fdt_add_subnode(tree, soc, "dsi-controller");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", CONTROLLER_PHANDLE))
		return EIO;
	node = fdt_add_subnode(tree, soc, "dsi-phy");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 2))
		return EIO;
	mdp = fdt_add_subnode(tree, soc, "mdp");
	if (mdp < 0 || add_panel(tree, mdp, "default-panel", DEFAULT_PANEL_PHANDLE) ||
	    add_panel(tree, mdp, "explicit-panel", EXPLICIT_PANEL_PHANDLE))
		return EIO;
	node = fdt_add_subnode(tree, soc, "qcom,dsi-display-primary");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible", "qcom,dsi-display") ||
	    fdt_setprop_string(tree, node, "label", "dsi-panel-reference-test") ||
	    fdt_setprop_u32(tree, node, "qcom,dsi-ctrl", CONTROLLER_PHANDLE) ||
	    fdt_setprop_u32(tree, node, "qcom,dsi-phy", 2))
		return EIO;
	if (c->active && fdt_setprop(tree, node, "qcom,dsi-display-active", NULL, 0))
		return EIO;
	if (set_reference(tree, "qcom,dsi-panel", c->explicit_length, c->explicit_phandle) ||
	    set_reference(tree, "qcom,dsi-default-panel", c->default_length, c->default_phandle))
		return EIO;
	f->dev.of = (of_node) {
		.fdt = &f->tree,
		.node = of_node_offset_by_phandle(tree, CONTROLLER_PHANDLE),
	};
	f->host = (qcom_dsi) { .dev = &f->dev };
	return 0;
}

static int build_explicit_fixture(struct reference_fixture *f)
{
	static const struct reference_case explicit_panel = {
		"explicit panel", 4, -1, EXPLICIT_PANEL_PHANDLE, 0, 0,
		EXPLICIT_PANEL_PHANDLE, true,
	};

	return build_fixture(f, &explicit_panel);
}

static int independent_panels(struct reference_fixture *f)
{
	enum { CONTROLLER1 = 5, PHY1 = 6 };
	static const struct reference_case primary = {
		"primary panel", -1, 4, 0, DEFAULT_PANEL_PHANDLE, 0,
		DEFAULT_PANEL_PHANDLE, true,
	};
	const fdt32_t controllers[] = {cpu_to_fdt32(CONTROLLER_PHANDLE), cpu_to_fdt32(CONTROLLER1)};
	const fdt32_t phys[] = {cpu_to_fdt32(2), cpu_to_fdt32(PHY1)};
	int parent, node, r;

	r = build_fixture(f, &primary);
	if (r)
		return r;
	parent = fdt_path_offset(f->tree, "/soc");
	node = fdt_add_subnode(f->tree, parent, "dsi-controller1");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "phandle", CONTROLLER1) ||
	    fdt_setprop_u32(f->tree, node, "cell-index", 1))
		return EIO;
	node = fdt_add_subnode(f->tree, parent, "dsi-phy1");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "phandle", PHY1))
		return EIO;
	node = fdt_node_offset_by_phandle(f->tree, CONTROLLER_PHANDLE);
	if (node < 0 || fdt_setprop_u32(f->tree, node, "cell-index", 0))
		return EIO;
	node = fdt_node_offset_by_phandle(f->tree, DEFAULT_PANEL_PHANDLE);
	if (node < 0 || fdt_setprop_u32(f->tree, node, "qcom,dsi-ctrl-num", 0))
		return EIO;
	node = fdt_node_offset_by_phandle(f->tree, EXPLICIT_PANEL_PHANDLE);
	if (node < 0 || fdt_setprop_u32(f->tree, node, "qcom,dsi-sec-ctrl-num", 1) ||
	    fdt_setprop_u32(f->tree, node, "qcom,dsi-sec-phy-num", 1))
		return EIO;
	node = fdt_path_offset(f->tree, DISPLAY_PATH);
	if (node < 0 || fdt_setprop_string(f->tree, node, "label", "primary") ||
	    fdt_setprop(f->tree, node, "qcom,dsi-ctrl", controllers, sizeof(controllers)) ||
	    fdt_setprop(f->tree, node, "qcom,dsi-phy", phys, sizeof(phys)))
		return EIO;
	node = fdt_add_subnode(f->tree, parent, "qcom,dsi-display-secondary");
	if (node < 0 || fdt_setprop_string(f->tree, node, "compatible", "qcom,dsi-display") ||
	    fdt_setprop_string(f->tree, node, "label", "secondary") ||
	    fdt_setprop(f->tree, node, "qcom,dsi-ctrl", controllers, sizeof(controllers)) ||
	    fdt_setprop(f->tree, node, "qcom,dsi-phy", phys, sizeof(phys)) ||
	    fdt_setprop_u32(f->tree, node, "qcom,dsi-default-panel", EXPLICIT_PANEL_PHANDLE))
		return EIO;

	f->host = (qcom_dsi) { .dev = &f->dev };
	f->dev.of.node = fdt_node_offset_by_phandle(f->tree, CONTROLLER_PHANDLE);
	r = dsi_downstream_resolve(&f->host);
	check(!r && f->host.downstream_active && f->host.downstream_intf_id == 1 &&
	      fdt_get_phandle(f->tree, f->host.downstream_panel.node) == DEFAULT_PANEL_PHANDLE &&
	      dsi_downstream_panel_owner(&f->host),
	      "bind the selected primary to its own controller");
	f->host = (qcom_dsi) { .dev = &f->dev };
	f->dev.of.node = fdt_node_offset_by_phandle(f->tree, CONTROLLER1);
	r = dsi_downstream_resolve(&f->host);
	check(!r && f->host.downstream_active && f->host.downstream_intf_id == 2 &&
	      fdt_get_phandle(f->tree, f->host.downstream_panel.node) == EXPLICIT_PANEL_PHANDLE &&
	      dsi_downstream_panel_owner(&f->host),
	      "bind the default secondary to its own controller despite overlapping wrappers");
	node = fdt_path_offset(f->tree, "/soc/qcom,dsi-display-secondary");
	if (node < 0 || fdt_setprop_string(f->tree, node, "status", "disabled"))
		return EIO;
	f->host = (qcom_dsi) { .dev = &f->dev };
	f->dev.of.node = fdt_node_offset_by_phandle(f->tree, CONTROLLER1);
	check(dsi_downstream_resolve(&f->host) == ENODEV,
	      "do not activate a disabled secondary wrapper");
	return 0;
}

static int reference_selftest(void)
{
	static const struct reference_case cases[] = {
		{ "resolve inactive default panel", -1, 4, 0, 3, 0, 3, false },
		{ "resolve active default panel", -1, 4, 0, 3, 0, 3, true },
		{ "retain explicit panel without default", 4, -1, 4, 0, 0, 4, true },
		{ "prefer explicit panel over default", 4, 4, 4, 3, 0, 4, true },
		{ "ignore default when explicit panel exists", 4, 1, 4, 3, 0, 4, true },
		{ "reject truncated explicit reference", 1, 4, 4, 3, EINVAL, 0, true },
		{ "reject empty explicit reference", 0, 4, 4, 3, ENOENT, 0, true },
		{ "reject null explicit reference", 4, 4, 0, 3, ENOENT, 0, true },
		{ "reject dangling explicit reference", 4, 4, 9, 3, ENOENT, 0, true },
		{ "reject truncated default reference", -1, 1, 0, 3, EINVAL, 0, true },
		{ "reject multiple default references", -1, 8, 0, 3, EINVAL, 0, true },
		{ "reject empty default reference", -1, 0, 0, 3, EINVAL, 0, true },
		{ "reject null default reference", -1, 4, 0, 0, ENOENT, 0, true },
		{ "reject dangling default reference", -1, 4, 0, 9, ENOENT, 0, true },
		{ "require a panel reference", -1, -1, 0, 0, ENOENT, 0, true },
	};
	struct reference_fixture *f = zalloc(sizeof(*f));
	int panel, timing, r = 0;

	if (!f)
		return ENOMEM;
	passed = failed = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		const struct reference_case *c = &cases[i];
		qcom_dsi *d = &f->host;

		r = build_fixture(f, c);
		if (r)
			goto out;
		r = dsi_downstream_resolve(d);
		check(r == c->error, c->name);
		check(c->error || !c->active ? !d->downstream_panel_valid :
		      d->downstream_panel_valid &&
		      fdt_get_phandle(f->tree, d->downstream_panel.node) == c->selected,
		      "publish only the selected valid panel reference");
		if (c->error)
			continue;
		if (!c->active) {
			check(!d->downstream_active && !d->downstream_intf_id &&
			      !d->downstream_mode.clock_khz,
			      "inactive panels publish neither an interface nor a mode");
			continue;
		}
		check(d->downstream_active == c->active &&
		      d->downstream_controller_index == 0 && d->downstream_intf_id == 1,
		      "panel fallback preserves wrapper activation and controller selection");
		check(!r && d->format == MIPI_DSI_FMT_RGB888 &&
		      d->mode_flags == MIPI_DSI_CLOCK_NON_CONTINUOUS &&
		      d->downstream_mode.hdisplay == 1440 && d->downstream_mode.vdisplay == 2560 &&
		      d->downstream_mode.htotal == 1700 && d->downstream_mode.vtotal == 2800 &&
		      d->downstream_mode.clock_khz == 285600,
		      "resolve the source-derived single-link RGB888 timing");
	}
	r = build_explicit_fixture(f);
	if (r)
		goto out;
	panel = of_node_offset_by_phandle(f->tree, EXPLICIT_PANEL_PHANDLE);
	if (panel < 0 || fdt_setprop_string(f->tree, panel, "status", "disabled")) {
		r = EIO;
		goto out;
	}
	f->dev.of.node = of_path_offset(f->tree, "/soc/dsi-controller");
	r = dsi_downstream_resolve(&f->host);
	check(r == ENODEV, "reject a disabled panel behind a DT reference");
	r = build_explicit_fixture(f);
	if (r)
		goto out;
	panel = of_node_offset_by_phandle(f->tree, EXPLICIT_PANEL_PHANDLE);
	if (panel < 0 || fdt_setprop_u32(f->tree, panel, "qcom,mdss-dsi-lane-0-state", 0)) {
		r = EIO;
		goto out;
	}
	f->dev.of.node = of_path_offset(f->tree, "/soc/dsi-controller");
	r = dsi_downstream_resolve(&f->host);
	check(r == EINVAL, "reject a valued lane state behind a DT reference");
	r = build_explicit_fixture(f);
	if (r)
		goto out;
	panel = of_node_offset_by_phandle(f->tree, EXPLICIT_PANEL_PHANDLE);
	timing = of_subnode_offset(f->tree, panel, "qcom,mdss-dsi-display-timings");
	timing = timing < 0 ? timing : fdt_first_subnode(f->tree, timing);
	if (timing < 0 ||
	    fdt_setprop_string(f->tree, timing, "qcom,compression-mode", "dsc") ||
	    fdt_setprop_u32(f->tree, timing, "qcom,mdss-dsc-version", 0x112)) {
		r = EIO;
		goto out;
	}
	f->dev.of.node = of_path_offset(f->tree, "/soc/dsi-controller");
	r = dsi_downstream_resolve(&f->host);
	check(r == ENOTSUP, "reject a truncated DSC version behind a DT reference");
	r = independent_panels(f);
	if (r)
		goto out;
	r = failed ? EIO : 0;
	log_info("DSI panel reference self test: %u passed, %u failed", passed, failed);
out:
	free(f);
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_panel_reference, "qcom-dsi-panel-reference",
			 "Qualcomm DSI panel reference self test", reference_selftest,
			 SELFTEST_DEFAULT);
