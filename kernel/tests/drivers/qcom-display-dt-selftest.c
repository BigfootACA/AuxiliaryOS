// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-display-dt-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include "../../drivers/soc/phy/qcom/qcom-dsi-phy/qcom-dsi-phy.h"
#include <kernel/tests/selftest.h>
#include <kernel/firmware/acpi-dt.h>
#include <stdlib.h>
#include <libfdt.h>
#include <kernel/core/of.h>

extern const unsigned char _binary_sm8550_downstream_dtb_start[];
extern const unsigned char _binary_sm8550_downstream_dtb_end[];

static bool match_driver(fdt tree, int node, const char *id,
			 const char *compatible)
{
	of_match *match = NULL;
	const driver *driver = driver_find_by_node(tree, node, &match);

	return driver && match && !strcmp(driver->id, id) &&
	       !strcmp(match->compatible, compatible);
}

static bool phy_resources(fdt tree, int node)
{
	device_mem resource[] = {
		{.base = 0xae95000, .length = 0xa00},
		{.base = 0xae95500, .length = 0x400},
		{.base = 0xae94200, .length = 0xa0},
	};
	device dev = {.of = {.fdt = &tree, .node = node}, .res = resource};
	qcom_dsi_phy phy = {.dev = &dev};
	of_match *match = NULL;
	const driver *driver;

	resource[0].next = &resource[1];
	resource[1].next = &resource[2];
	driver = driver_find_by_node(tree, node, &match);
	if (!driver || !match || !match->data)
		return false;
	phy.variant = match->data;
	return !dsi_phy_map_resources(&phy) &&
	       phy.base == (uint8_t *)0xae95000 &&
	       phy.lane_base == (uint8_t *)0xae95200 &&
	       phy.pll_base == (uint8_t *)0xae95500 &&
	       phy.base_length == 0xa00 && phy.lane_length == 0x800 &&
	       phy.pll_length == 0x400 &&
	       phy.variant->quirks == DSI_PHY_QUIRK_V5_2;
}

/* Exercise the published AML, including the link from the panel XML to
 * the matching connection in RESI and _CRS. */
enum reset_case { THREE_STEPS, FOUR_STEPS, CONFLICT, ZERO_INITIAL, NO_TIMING, NO_LINE };

static bool panel_reset_aml(fdt tree, enum reset_case variant)
{
	extern const driver_acpi_ops qcom_mdss_acpi;
	acpi_dt_context *ctx = calloc(1, sizeof(*ctx));
	int mdss = fdt_path_offset(tree, "/soc/qcom,mdss_mdp@ae00000");
	int gpio = fdt_path_offset(tree, "/soc/pinctrl@f100000");
	aml_bytes aml, io, dependency;
	bool ok = false;
	bool connected = variant == THREE_STEPS || variant == FOUR_STEPS || variant == CONFLICT;

	if (!ctx || mdss < 0 || gpio < 0) {
		free(ctx);
		return false;
	}
	ctx->fdt = tree;
	acpi_namespace_init(&ctx->namespace);
	if (acpi_namespace_record_verbatim(&ctx->namespace, gpio, DSDT_SYSTEM_BUS, "GIO0")) {
		acpi_namespace_free(&ctx->namespace);
		free(ctx);
		return false;
	}
	aml_bytes_init(&aml);
	aml_bytes_init(&io);
	aml_bytes_init(&dependency);
	aml_gen_name_ref(&dependency, DSDT_SYSTEM_BUS ".GIO0");
	qcom_mdss_acpi.dt_describe(&aml, ctx, mdss, 0);
	aml_gen_rd_gpio_io(&io, 0x85, false, DSDT_SYSTEM_BUS ".GIO0");
#define contains(s) memmem(aml.data, aml.size, s, sizeof(s) - 1)
	ok = !aml.error && !io.error && !dependency.error && aml.size && io.size && dependency.size &&
	     !!memmem(aml.data, aml.size, dependency.data, dependency.size) == connected &&
	     contains("PCFG") && contains("<PanelDescription>") &&
	     !!memmem(aml.data, aml.size, io.data, io.size) == connected &&
	     !!contains("PANEL_RESET_133\0\x0d" "DISPLAY\0") == connected &&
	     !!contains("<Display1Reset1Info>") == connected &&
	     !!contains("<Display1Reset1DelaysMs>") == connected &&
	     !!contains("<DisplayResetGpio>133</DisplayResetGpio>") == (variant != NO_LINE) &&
	     !!contains("<PowerOffSequence>\n 2 0 0\n") == (variant != NO_LINE) &&
	     !!contains("<DisplayResetInfo>") == (variant != NO_LINE && variant != NO_TIMING);
	if (variant == THREE_STEPS)
		ok = ok && contains("<Display1Reset1Info>PANEL_RESET_133,0,10000,1</Display1Reset1Info>") &&
		     contains("<Display1Reset1DelaysMs>0,10,40</Display1Reset1DelaysMs>");
	if (variant == FOUR_STEPS || variant == CONFLICT)
		ok = ok && contains("<Display1Reset1Info>PANEL_RESET_133,0,3000,1</Display1Reset1Info>") &&
		     contains("<Display1Reset1DelaysMs>11,1,10</Display1Reset1DelaysMs>");
#undef contains
	aml_bytes_free(&dependency);
	aml_bytes_free(&io);
	aml_bytes_free(&aml);
	acpi_namespace_free(&ctx->namespace);
	free(ctx);
	return ok;
}

static void test_panel_reset(fdt source, const char *selection, bool *results)
{
	int size = fdt_totalsize(source) + 512;
	fdt tree = malloc(size);
	int mdss, chosen, panel;
	const char *prop = "qcom,mdss-dsi-reset-sequence";
	fdt32_t seq[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(11), cpu_to_fdt32(1), cpu_to_fdt32(1),
		cpu_to_fdt32(0), cpu_to_fdt32(3), cpu_to_fdt32(1), cpu_to_fdt32(10),
	};

	if (!tree || fdt_open_into(source, tree, size))
		goto out;
	mdss = fdt_path_offset(tree, "/soc/qcom,mdss_mdp@ae00000");
	if (mdss < 0 || fdt_setprop_string(tree, mdss, "compatible", "qcom,test-mdss"))
		goto out;
	chosen = fdt_add_subnode(tree, 0, "chosen");
	if (chosen < 0 || fdt_setprop_string(tree, chosen, "bootargs", selection))
		goto out;
	results[THREE_STEPS] = panel_reset_aml(tree, THREE_STEPS);
	panel = fdt_path_offset(tree, "/soc/qcom,mdss_dsi_rm692h0_1116_2480_amoled_cmd");
	if (panel < 0 || fdt_setprop(tree, panel, prop, seq, sizeof(seq)))
		goto out;
	results[FOUR_STEPS] = panel_reset_aml(tree, FOUR_STEPS);
	/* A generic overlay must not redirect the GPIO used by the legacy panel. */
	int gpio = fdt_path_offset(tree, "/soc/pinctrl@f100000");
	if (gpio < 0)
		goto out;
	fdt32_t overlay[] = {cpu_to_fdt32(fdt_get_phandle(tree, gpio)), cpu_to_fdt32(31), 0};
	if (fdt_setprop(tree, panel, "reset-gpios", overlay, sizeof(overlay)))
		goto out;
	results[CONFLICT] = panel_reset_aml(tree, CONFLICT);
	if (fdt_delprop(tree, panel, "reset-gpios"))
		goto out;
	seq[1] = 0;
	if (fdt_setprop(tree, panel, prop, seq, sizeof(seq)))
		goto out;
	results[ZERO_INITIAL] = panel_reset_aml(tree, ZERO_INITIAL);
	if (fdt_delprop(tree, panel, prop))
		goto out;
	results[NO_TIMING] = panel_reset_aml(tree, NO_TIMING);
	if (!fdt_delprop(tree, panel, "qcom,platform-reset-gpio"))
		results[NO_LINE] = panel_reset_aml(tree, NO_LINE);
out:
	free(tree);
}

static int qcom_display_dt_selftest(void)
{
	static qcom_dsi fixture;
	char selection[96];
	const unsigned char *start = _binary_sm8550_downstream_dtb_start;
	const unsigned char *end = _binary_sm8550_downstream_dtb_end;
	qcom_dsi_supply_config supply = {0};
	device dev = {0}, mdss_dev = {0};
	display_timing mode = {0};
	of_phandle_args *specs = NULL;
	unsigned int count = 0, passed = 0, failed = 0;
	fdt tree;
	int ctrl0, ctrl1, display, mdss, panel, phy0, phy1, r;
	uint32_t width_mm = 0, height_mm = 0;
	bool good;
#define check(_condition, _message)                                            \
	do {                                                                   \
		if (_condition) {                                              \
			passed++;                                              \
		} else {                                                       \
			failed++;                                              \
			log_error("FAIL: %s", _message);                       \
		}                                                              \
	} while (0)
	memzero(&fixture, sizeof(fixture));
	if (!start || !end || end <= start) {
		log_error("display fixture has invalid bounds");
		return EINVAL;
	}
	memset(&fixture, 0, sizeof(fixture));
	snprintf(selection, sizeof(selection), "msm_drm.dsi_display0=%s:",
		 "qcom,mdss_dsi_rm692h0_1116_2480_amoled_cmd");
	tree = (void *)start;
	if (fdt_check_header(tree)) {
		log_error("display fixture is not a valid FDT");
		return EINVAL;
	}
	memset(&fixture, 0, sizeof(fixture));
	ctrl0 = of_path_offset(tree, "/soc/qcom,mdss_dsi_ctrl0@ae94000");
	ctrl1 = of_path_offset(tree, "/soc/qcom,mdss_dsi_ctrl1@ae96000");
	display = of_path_offset(tree, "/soc/qcom,dsi-display-primary");
	mdss = of_path_offset(tree, "/soc/qcom,mdss_mdp@ae00000");
	panel = of_path_offset(
		tree, "/soc/qcom,mdss_dsi_rm692h0_1116_2480_amoled_cmd");
	phy0 = of_path_offset(tree, "/soc/qcom,mdss_dsi_phy0@ae95500");
	phy1 = of_path_offset(tree, "/soc/qcom,mdss_dsi_phy1@ae97500");
	good = ctrl0 >= 0 && ctrl1 >= 0 && display >= 0 && mdss >= 0 &&
	       panel >= 0 && phy0 >= 0 && phy1 >= 0;
	check(good, "find every downstream display node");
	if (!good)
		goto out;
	check(match_driver(tree, mdss, "qcom-mdss", "qcom,sde-kms"),
	      "match the downstream MDSS binding");
	check(match_driver(tree, ctrl0, "qcom-dsi", "qcom,dsi-ctrl-hw-v2.7") &&
		      match_driver(tree, ctrl1, "qcom-dsi",
				   "qcom,dsi-ctrl-hw-v2.7"),
	      "match both downstream DSI 2.7 controllers");
	check(match_driver(tree, phy0, "qcom-dsi-phy", "qcom,dsi-phy-v5.2") &&
		      match_driver(tree, phy1, "qcom-dsi-phy",
				   "qcom,dsi-phy-v5.2"),
	      "match both downstream DSI V5.2 PHYs");
	check(phy_resources(tree, phy0) && phy_resources(tree, phy1),
	      "map the embedded lane and PLL windows of both PHYs");
	snprintf(dev.id, sizeof(dev.id), "%s", "display-dt-test");
	dev.of.fdt = &tree;
	dev.of.node = ctrl0;
	memset(&fixture, 0, sizeof(fixture));
	fixture.dev = &dev;
	r = dsi_downstream_resolve(&fixture);
	check(!r && fixture.downstream && fixture.downstream_active &&
		      fixture.downstream_panel_valid,
	      "resolve the active downstream command panel");
	check(fixture.downstream_display.node == display &&
		      fixture.downstream_panel.node == panel &&
		      fixture.downstream_controller_index == 0 &&
		      fixture.downstream_intf_id == 1,
	      "select the primary display on DSI interface 1");
	check(fixture.mode_flags == MIPI_DSI_CLOCK_NON_CONTINUOUS &&
		      fixture.format == MIPI_DSI_FMT_RGB101010 &&
		      fixture.lanes == 4 && !fixture.cphy && !fixture.bonded &&
		      fixture.channel == 0,
	      "decode a four-lane 10-bit command-mode link");
	check(fixture.downstream_mode.hdisplay == 1116 &&
		      fixture.downstream_mode.vdisplay == 2480 &&
		      fixture.downstream_mode.hsync_start == 1142 &&
		      fixture.downstream_mode.hsync_end == 1150 &&
		      fixture.downstream_mode.htotal == 1226 &&
		      fixture.downstream_mode.vsync_start == 2536 &&
		      fixture.downstream_mode.vsync_end == 2544 &&
		      fixture.downstream_mode.vtotal == 2552 &&
		      fixture.downstream_mode.clock_khz == 375450,
	      "decode the 1116x2480 120 Hz panel timing");
	check(fixture.downstream_dsc_valid &&
		      fixture.dsc == &fixture.downstream_dsc &&
		      fixture.dsc->dsc_version_major == 1 &&
		      fixture.dsc->dsc_version_minor == 2 &&
		      fixture.dsc->bits_per_component == 10 &&
		      fixture.dsc->bits_per_pixel == 0xa0 &&
		      fixture.dsc->pic_width == 1116 &&
		      fixture.dsc->pic_height == 2480 &&
		      fixture.dsc->slice_width == 558 &&
		      fixture.dsc->slice_height == 20 &&
		      fixture.dsc->slice_count == 2 &&
		      fixture.dsc->block_pred_enable &&
		      fixture.downstream_slices_per_packet == 2,
	      "decode the panel DSC 1.2 configuration");
	check(fixture.downstream_mixers == 2 &&
		      fixture.downstream_dsc_count == 2 &&
		      fixture.downstream_interfaces == 1 &&
		      fixture.downstream_topology_index == 0,
	      "decode the two-mixer compressed command topology");
	check(fixture.downstream_te_external &&
		      fixture.dma_trigger == DSI_TRIG_DMA_SW &&
		      fixture.downstream_insert_dcs_command &&
		      fixture.downstream_wr_mem_start == 0x2c &&
		      fixture.downstream_wr_mem_continue == 0x3c,
	      "decode external TE and software-triggered command DMA");
	check(fixture.phy_timing.dphy_timing_valid &&
		      fixture.phy_timing.clk_pre_valid &&
		      fixture.phy_timing.clk_post_valid &&
		      fixture.phy_timing.dphy_timing[0] == 0x00 &&
		      fixture.phy_timing.dphy_timing[1] == 0x2b &&
		      fixture.phy_timing.clk_pre == 0x23 &&
		      fixture.phy_timing.clk_post == 0x10,
	      "decode the downstream D-PHY timing bytes");
	check(fixture.downstream_on_command_count == 8 &&
		      fixture.downstream_off_command_count == 2,
	      "validate the panel command streams");
	r = dsi_downstream_panel_supply_config(&fixture, "vci", &supply);
	check(!r && supply.present && supply.have_voltage &&
		      supply.min_uv == 3000000 && supply.max_uv == 3000000 &&
		      supply.enable_load == 10000,
	      "decode the panel VCI rail");
	r = dsi_downstream_panel_supply_config(&fixture, "vddio", &supply);
	check(!r && supply.present && supply.min_uv == 1800000 &&
		      supply.max_uv == 1800000 &&
		      supply.enable_load == 200000 &&
		      supply.disable_load == 80 && supply.post_on_ms == 20,
	      "decode the panel I/O rail and stabilization delay");
	dsi_downstream_physical_size(&fixture, &width_mm, &height_mm);
	check(width_mm == 71 && height_mm == 157,
	      "decode the panel physical size");
	r = dsi_downstream_get_modes(&fixture, &mode, 1);
	check(r == 1 && mode.hdisplay == 1116 && mode.vdisplay == 2480 &&
		      (mode.flags & DISPLAY_TIMING_PREFERRED),
	      "publish the panel mode to the display core");
	r = dsi_calculate_rates(&fixture, &fixture.downstream_mode);
	check(!r && fixture.pixel_rate == 147913826 &&
		      fixture.byte_rate == 138669212 && fixture.bit_rate == 1109353696,
	      "calculate the compressed command-link rates");
	mdss_dev.of.fdt = &tree;
	mdss_dev.of.node = mdss;
	check(qcom_dsi_firmware_scanout_selected(&mdss_dev, selection) ==
		      BIT(1),
	      "retain the bootloader splash on the selected DSI interface");
	{
		of_node source = {.fdt = &tree, .node = panel};

		r = dsi_splash_clock_specs(&source, selection, &specs, &count);
	}
	check(!r && count == 19 && specs && specs[0].node.node == phy0 &&
		      specs[0].args[0] == 0 && specs[1].args[0] == 1 &&
		      specs[2].node.node == phy1 && specs[2].args[0] == 2 &&
		      specs[3].args[0] == 3 && specs[4].args[0] == 0x3d,
	      "retain selected display clocks without duplicate providers");
	{
		bool reset[NO_LINE + 1] = {0};

		test_panel_reset(tree, selection, reset);
		check(reset[THREE_STEPS], "link the panel reset GPIO in _CRS, RESI and the panel ROM");
		check(reset[FOUR_STEPS], "carry the initial assertion and settling delays separately");
		check(reset[CONFLICT], "prefer the downstream reset GPIO in both the panel ROM and _CRS");
		check(reset[ZERO_INITIAL], "do not publish a four-step reset with zero initial delay");
		check(reset[NO_TIMING], "retain the legacy GPIO when the sequence is absent");
		check(reset[NO_LINE], "omit the reset connection when the panel has no reset GPIO");
	}
out:
	free(specs);
	memset(&fixture, 0, sizeof(fixture));
	log_info("=== Qualcomm display DT self test: %u passed, %u failed ===",
		 passed, failed);
	return failed ? EIO : 0;
#undef check
}

REGISTER_DRIVER_SELFTEST(qcom_display_dt, "qcom-display-dt",
			 "Qualcomm downstream display DT fixture",
			 qcom_display_dt_selftest, SELFTEST_DEFAULT);
