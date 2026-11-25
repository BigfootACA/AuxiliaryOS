// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dsi-link-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include "../../drivers/soc/phy/qcom/qcom-dsi-phy/qcom-dsi-phy.h"
#include <kernel/tests/selftest.h>
#include <libfdt.h>

struct parent_state {
	clk_hw hw;
	clk_hw *parents[2];
	unsigned int selected;
	int reject;
};

struct link_fixture {
	device dev;
	qcom_dsi host;
	clk_fixed_rate old, target, pixel;
	struct parent_state sources[2];
	bool registered[5];
	uint64_t panel_storage[128];
	fdt panel_tree;
	qcom_dsi_phy phys[2];
	uint32_t common[2][0x200 / 4];
	uint32_t lanes[2][0x280 / 4];
	uint32_t pll[2][0x300 / 4];
};

static struct link_fixture *retained;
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

static unsigned int parent_get(clk_hw *hw)
{
	struct parent_state *state = hw->private;

	return state->selected;
}

static int parent_set(clk_hw *hw, unsigned int index)
{
	struct parent_state *state = hw->private;

	if (index == (unsigned int)state->reject)
		return EIO;
	state->selected = index;
	return 0;
}

static const clk_ops parent_ops = {.get_parent = parent_get, .set_parent = parent_set};

static int parent_test(struct link_fixture *fixture)
{
	qcom_dsi *d = &fixture->host;
	clk_hw *hws[5];
	int r;

	hws[0] = clk_fixed_rate_init(&fixture->old, "dsi-link-test-old", 19200000);
	hws[1] = clk_fixed_rate_init(&fixture->target, "dsi-link-test-pll", 600000000);
	hws[2] = clk_fixed_rate_init(&fixture->pixel, "dsi-link-test-pixel-pll", 155928000);
	for (unsigned int i = 0; i < 2; i++) {
		struct parent_state *state = &fixture->sources[i];

		state->parents[0] = hws[0];
		state->parents[1] = hws[i + 1];
		state->reject = -1;
		state->hw = (clk_hw){
		    .name = i ? "dsi-link-test-pixel" : "dsi-link-test-byte",
		    .parents = state->parents,
		    .num_parents = 2,
		    .ops = &parent_ops,
		    .private = state,
		};
		hws[i + 3] = &state->hw;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(hws); i++) {
		r = clk_hw_register(hws[i]);
		if (r)
			return r;
		fixture->registered[i] = true;
	}
	d->dev = &fixture->dev;
	d->clock_names[0] = "byte_src";
	d->clock_names[1] = "pixel_src";
	d->clock_names[2] = "dsi_pll_byte";
	d->clock_names[3] = "dsi_pll_pixel";
	d->clocks[0] = clk_get_by_name(d->dev, hws[3]->name);
	d->clocks[1] = clk_get_by_name(d->dev, hws[4]->name);
	d->clocks[2] = clk_get_by_name(d->dev, hws[1]->name);
	d->clocks[3] = clk_get_by_name(d->dev, hws[2]->name);
	d->clock_count = 4;
	if (!d->clocks[0] || !d->clocks[1] || !d->clocks[2] || !d->clocks[3])
		return errno ?: EIO;
	fixture->sources[1].reject = 1;
	check(dsi_set_link_parents(d, false) == EIO && fixture->sources[0].selected == 1 &&
		  fixture->sources[1].selected == 0 && d->saved_parents[0] && !d->saved_parents[1],
	      "retain the first parent lease when the second runtime switch fails");
	check(!dsi_restore_link_parents(d) && !fixture->sources[0].selected && !d->saved_parents[0],
	      "restore the partial clock switch before stopping its source");
	fixture->sources[1].reject = -1;
	check(!dsi_set_link_parents(d, false) && fixture->sources[0].selected == 1 &&
		  fixture->sources[1].selected == 1 && d->saved_parents[0]->hw == hws[0] &&
		  d->saved_parents[1]->hw == hws[0],
	      "both runtime RCGs select the requested PLL and hold their previous parents");
	fixture->sources[0].reject = 0;
	check(dsi_restore_link_parents(d) == EIO && fixture->sources[0].selected == 1 &&
		  !fixture->sources[1].selected && d->saved_parents[0] && !d->saved_parents[1],
	      "failed reverse-order restore retains only its unfinished clock lease");
	fixture->sources[0].reject = -1;
	check(!dsi_restore_link_parents(d) && !fixture->sources[0].selected &&
		  !d->saved_parents[0] && !d->saved_parents[1],
	      "retry the exact unfinished restore without switching completed clocks again");

	static const char primary[] = "pll_byte_clk0\0pll_dsi_clk0";
	static const char secondary[] = "pll_byte_clk1\0pll_dsi_clk1";
	fixture->panel_tree = fixture->panel_storage;
	if (fdt_create_empty_tree(fixture->panel_tree, sizeof(fixture->panel_storage)) ||
	    fdt_setprop(fixture->panel_tree, 0, "qcom,dsi-select-clocks", primary, sizeof(primary)) ||
	    fdt_setprop(fixture->panel_tree, 0, "qcom,dsi-select-sec-clocks", secondary, sizeof(secondary)))
		return EIO;
	d->downstream = d->downstream_active = d->downstream_secondary = true;
	d->downstream_panel = (of_node){.fdt = &fixture->panel_tree, .node = 0};
	d->clock_names[0] = "byte_clk_rcg";
	d->clock_names[1] = "pixel_clk_rcg";
	d->clock_names[2] = "pll_byte_clk1";
	d->clock_names[3] = "pll_dsi_clk1";
	check(!dsi_set_link_parents(d, true) && clk_get_parent(d->clocks[0]) == hws[0] &&
	      clk_get_parent(d->clocks[1]) == hws[0],
	      "adopting downstream firmware leaves its parent selection alone");
	r = dsi_set_link_parents(d, false);
	check(!r && clk_get_parent(d->clocks[0]) == hws[1] &&
	      clk_get_parent(d->clocks[1]) == hws[2],
	      "secondary cold link selects its declared PLLs instead of the boot oscillator");
	check(!dsi_restore_link_parents(d) && clk_get_parent(d->clocks[0]) == hws[0] &&
	      clk_get_parent(d->clocks[1]) == hws[0],
	      "retiring the secondary link returns both RCGs to the oscillator");
	return 0;
}

static void phy_test(struct link_fixture *fixture)
{
	static const qcom_dsi_phy_variant variant = {
	    .name = "RAM v7.2",
	    .generation = QCOM_DSI_PHY_7NM,
	    .quirks = DSI_PHY_QUIRK_V7_2,
	    .min_pll_rate = 600000000,
	    .max_pll_rate = 5000000000ULL,
	};
	qcom_dsi_phy *source = &fixture->phys[0], *sink = &fixture->phys[1];
	qcom_dsi_phy_config config = {
	    .bit_rate = 1200000000,
	    .pixel_rate = 160000000,
	    .esc_rate = 19200000,
	    .lanes = 4,
	    .continuous_clock = true,
	};
	uint64_t rate = 0;
	unsigned int divider = 0, mux = 0;
	int r;

	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi_phy *d = &fixture->phys[i];

		d->dev = &fixture->dev;
		d->variant = &variant;
		d->id = i;
		d->base = (uint8_t *)fixture->common[i];
		d->base_length = sizeof(fixture->common[i]);
		d->lane_base = (uint8_t *)fixture->lanes[i];
		d->pll_base = (uint8_t *)fixture->pll[i];
		d->lane = (phy){.ops = &qcom_dsi_phy_ops, .private = d};
		d->initialized = true;
		spinlock_init(&d->lock);
		fixture->common[i][0x140 / 4] = 1;
	}
	config.usecase = QCOM_DSI_PHY_MASTER;
	config.pll_peer = &source->lane;
	check(dsi_phy_validate_usecase(source, &config) == EINVAL,
	      "reject self-referential shared PLL configuration");
	config.pll_peer = &sink->lane;
	r = qcom_dsi_phy_ops.configure(&source->lane, &config);
	check(!r, "configure the PLL source with an explicit native peer");
	config.usecase = QCOM_DSI_PHY_SLAVE;
	config.pll_peer = &source->lane;
	r = qcom_dsi_phy_ops.configure(&sink->lane, &config);
	check(!r, "configure the second PHY for the external shared source");
	check(qcom_dsi_phy_ops.power_on(&source->lane) == EINVAL && !source->powered &&
		  !source->hardware_on && !source->pll_on,
	      "a master cannot start its PLL before the slave PHY is powered");
	r = qcom_dsi_phy_ops.power_on(&sink->lane);
	check(!r && sink->powered && !sink->pll_on &&
		  (fixture->common[1][0x14 / 4] & (3U << 2)) == BIT(2) &&
		  !fixture->common[1][0x3c / 4] && !fixture->pll[1][0xe0 / 4],
	      "power the external-clock PHY without programming or starting another VCO");
	fixture->pll[0][0x1b0 / 4] = 1;
	r = qcom_dsi_phy_ops.power_on(&source->lane);
	check(!r && source->powered && source->pll_on && !sink->pll_on &&
		  fixture->common[0][0x1b0 / 4] == 7 && fixture->common[0][0x3c / 4] == 1,
	      "the v7.2 source enables ATB output and starts the single seeded RAM PLL");
	/* Linux v7.2 values for a 1.2 GHz VCO: 31.25 x 2 x 19.2 MHz, below 1.3 GHz and 1.557 GHz. */
	check(source->vco_rate == 1200000000 && fixture->pll[0][0xe0 / 4] == 31 &&
		  !fixture->pll[0][0xe4 / 4] && !fixture->pll[0][0xe8 / 4] &&
		  fixture->pll[0][0xec / 4] == 1 && fixture->pll[0][0x248 / 4] == 0xa0 &&
		  fixture->pll[0][0x240 / 4] == 0x08 && fixture->pll[0][0x258 / 4] == 0x01,
	      "the v7.2 source programs the Linux divider, inverter and VCO bands");
	check((fixture->common[1][0x14 / 4] & (3U << 2)) == BIT(2) &&
		  (fixture->common[0][0x14 / 4] & BIT(5)) &&
		  (fixture->common[1][0x14 / 4] & BIT(5)) &&
		  fixture->common[0][0x10 / 4] == fixture->common[1][0x10 / 4] &&
		  source->pixel_rate == 150000000 && sink->pixel_rate == 150000000,
	      "mirror shared divisors and report the real rounded pixel source frequency");
	check(!dsi_phy_pixel_dividers(source, 600000000, &divider, &mux, &rate) && divider == 2 &&
		  !mux && rate == 600000000,
	      "round a real parent rate suitable for the DISPCC four-fifteenths pixel ratio");
	check(qcom_dsi_phy_ops.power_off_checked(&sink->lane) == EBUSY && sink->powered,
	      "retain the slave resources while its master still drives shared clocks");
	check(!qcom_dsi_phy_ops.power_off_checked(&source->lane) && !source->pll_on &&
		  !(fixture->common[1][0x14 / 4] & BIT(5)) && !fixture->common[1][0x1c / 4],
	      "stop the source and both global clock gates before retiring the slave");
	check(!qcom_dsi_phy_ops.power_off_checked(&sink->lane) && !sink->powered,
	      "the slave can stop once the shared VCO has retired");
	check(!qcom_dsi_phy_ops.exit_checked(&source->lane) &&
		  !qcom_dsi_phy_ops.exit_checked(&sink->lane) && !source->config.pll_peer &&
		  !sink->config.pll_peer,
	      "drop borrowed pair identities only after both sides have stopped");
}

static int qcom_dsi_link_selftest(void)
{
	struct link_fixture *fixture;
	clk_hw *hws[5];
	int r, cleanup;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	strlcpy(fixture->dev.id, "dsi-link-test", sizeof(fixture->dev.id));
	r = parent_test(fixture);
	if (!r)
		phy_test(fixture);
	fixture->sources[0].reject = fixture->sources[1].reject = -1;
	cleanup = dsi_restore_link_parents(&fixture->host);
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	for (unsigned int i = 0; i < fixture->host.clock_count; i++)
		clk_put(fixture->host.clocks[i]);
	hws[0] = &fixture->old.hw;
	hws[1] = &fixture->target.hw;
	hws[2] = &fixture->pixel.hw;
	hws[3] = &fixture->sources[0].hw;
	hws[4] = &fixture->sources[1].hw;
	for (unsigned int i = ARRAY_SIZE(hws); i; i--)
		if (fixture->registered[i - 1]) {
			cleanup = clk_hw_unregister(hws[i - 1]);
			if (cleanup) {
				retained = fixture;
				return cleanup;
			}
		}
	free(fixture);
	log_info("Qualcomm DSI link self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_link, "qcom-dsi-link", "Qualcomm DSI shared clocks and rollback",
			 qcom_dsi_link_selftest, SELFTEST_DEFAULT);
