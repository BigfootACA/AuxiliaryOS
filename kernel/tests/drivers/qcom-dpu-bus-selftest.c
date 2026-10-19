// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dpu-bus-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dp/qcom-dp.h"
#include <kernel/tests/selftest.h>
#include <stdlib.h>
#include <string.h>

struct bus_fixture {
	qcom_dpu dpu;
	qcom_dp dp;
	qcom_dp_variant variant;
	device dev;
	clk_hw pixel_hw;
	clk pixel;
	uint64_t pixel_rate;
	uint32_t link[0x600 / 4];
	uint32_t p0[0x100 / 4];
	uint8_t *registers;
};

static unsigned int passed, failed;
static struct bus_fixture *retained;
static const display_timing mode = {
	.clock_khz = 148500, .hdisplay = 1920, .hsync_start = 2008,
	.hsync_end = 2052, .htotal = 2200, .vdisplay = 1080,
	.vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
};

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int pixel_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent)
{
	struct bus_fixture *fixture = hw->private;

	(void)parent;
	fixture->pixel_rate = rate;
	return 0;
}

static const clk_ops pixel_ops = { .set_rate = pixel_set_rate };

static int program_dp_source(struct bus_fixture *fixture, bool wide)
{
	qcom_dp *dp = &fixture->dp;
	int r;

	fixture->variant.wide_bus = wide;
	dp->trained = dp->phy_powered = true;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK);
	fixture->link[REG_DP_MAINLINK_READY / 4] = DP_MAINLINK_READY_VIDEO;
	r = qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &mode);
	check(!r && fixture->pixel_rate == (wide ? 74250000 : 148500000) &&
	      !!(fixture->p0[MMSS_DP_INTF_CONFIG / 4] & DP_INTF_CONFIG_DATABUS_WIDEN) == wide,
	      "DP pixel rate and P0 bus width follow the same match data");
	qcom_dp_mainlink_disable(dp);
	dp->streaming = dp->sink.stream_enabled = false;
	dp->phy_powered = false;
	return r;
}

static int timing_tests(struct bus_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	display_timing odd = mode;
	uint64_t wide_rate;
	int r;

	dpu->variant = &dpu_v4_0_sdm845;
	check(dpu_output_bus_configure(pipe, 2) == ENOTSUP && !pipe->pixels_per_clock,
	      "legacy interfaces reject unsupported widening without changing state");
	dpu->variant = &dpu_v12_0_sm8750;
	r = dpu_output_bus_configure(pipe, 2);
	if (!r) {
		dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_MASTER, UINT32_MAX);
		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	}
	check(!r && dpu_read(dpu, 0x34000 + INTF_HSYNC_CTL) == ((1100U << 16) | 22) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_HCTL) == ((1099U << 16) | 140) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_DATA_HCTL) == ((1099U << 16) | 140) &&
	      dpu_read(dpu, 0x34000 + INTF_VSYNC_PERIOD_F0) == 1237500 &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_V_START_F0) == 49640 &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_V_END_F0) == 1237499 &&
	      dpu_read(dpu, 0x34000 + INTF_ACTIVE_V_END_F0) == 1237639 &&
	      dpu_read(dpu, 0x34000 + INTF_CONFIG2) ==
		(INTF_CFG2_DATABUS_WIDEN | INTF_CFG2_DATA_HCTL_EN),
	      "wide 1080p shifts blanking to bottom right and uses 1100 interface cycles");
	check(!r && !dpu_read(dpu, dpu->variant->ctl[0] + CTL_INTF_MASTER),
	      "a solo video interface clears stale split-master state");
	if (r)
		return r;
	check(dpu_output_bus_configure(pipe, 1) == EBUSY && pipe->pixels_per_clock == 2 &&
	      !dpu_output_bus_configure(pipe, 2),
	      "a live interface rejects width changes while unchanged width is idempotent");
	r = program_dp_source(fixture, true);
	wide_rate = fixture->pixel_rate;
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	r = dpu_output_bus_configure(pipe, 1);
	if (!r)
		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x34000 + INTF_HSYNC_CTL) == ((2200U << 16) | 44) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_HCTL) == ((2111U << 16) | 192) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_DATA_HCTL) == ((2111U << 16) | 192) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_V_START_F0) == 90392 &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_V_END_F0) == 2466111 &&
	      dpu_read(dpu, 0x34000 + INTF_ACTIVE_V_END_F0) == 2466391 &&
	      dpu_read(dpu, 0x34000 + INTF_CONFIG2) == INTF_CFG2_DATA_HCTL_EN,
	      "narrow restoration clears widening and restores unshifted DP blanking");
	if (!r)
		r = program_dp_source(fixture, false);
	check(!r && wide_rate * 2200 == fixture->pixel_rate * 1100,
	      "wide and narrow pixel clocks describe the same scanline duration");
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	odd.hdisplay = 1919;
	odd.hsync_start = 2008;
	odd.hsync_end = 2053;
	odd.htotal = 2203;
	r = dpu_output_bus_configure(pipe, 2);
	if (!r)
		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &odd);
	check(!r && dpu_read(dpu, 0x34000 + INTF_HSYNC_CTL) == ((1100U << 16) | 22) &&
	      dpu_read(dpu, 0x34000 + INTF_DISPLAY_HCTL) == ((1099U << 16) | 141),
	      "odd width and merged porches use mainline component rounding rather than total division");
	return r ? r : dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
}

static int polarity_tests(struct bus_fixture *fixture)
{
	static const struct {
		qcom_dpu_intf_type type;
		uint32_t flags, polarity;
	} cases[] = {
		{ QCOM_DPU_INTF_DP, DISPLAY_TIMING_PHSYNC | DISPLAY_TIMING_PVSYNC, 0 },
		{ QCOM_DPU_INTF_DP, DISPLAY_TIMING_NHSYNC | DISPLAY_TIMING_NVSYNC, 3 },
		{ QCOM_DPU_INTF_DP, DISPLAY_TIMING_NHSYNC | DISPLAY_TIMING_PVSYNC, 1 },
		{ QCOM_DPU_INTF_DP, DISPLAY_TIMING_PHSYNC | DISPLAY_TIMING_NVSYNC, 2 },
		{ QCOM_DPU_INTF_DSI, DISPLAY_TIMING_NHSYNC | DISPLAY_TIMING_NVSYNC, 0 },
		{ QCOM_DPU_INTF_DSI, DISPLAY_TIMING_PHSYNC | DISPLAY_TIMING_PVSYNC, 0 },
	};
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	int r;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		display_timing timing = mode;
		uint32_t base;

		pipe->intf_type = cases[i].type;
		pipe->intf_id = 0;
		if (cases[i].type == QCOM_DPU_INTF_DSI)
			pipe->intf_id = 1;
		base = dpu->variant->intf[pipe->intf_id];
		timing.flags = cases[i].flags;
		dpu_block_write(dpu, base, INTF_POLARITY_CTL, UINT32_MAX);
		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &timing);
		check(!r && dpu_read(dpu, base + INTF_POLARITY_CTL) == cases[i].polarity,
		      "DP uses active-low sync bits while DSI always uses active-high sync");
		if (!r)
			r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
		if (r)
			return r;
	}
	pipe->intf_type = QCOM_DPU_INTF_DP;
	pipe->intf_id = 0;
	return 0;
}

static int config_tests(struct bus_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	uint32_t base = dpu->variant->intf[pipe->intf_id];
	uint32_t active = INTF_CFG_ACTIVE_H_EN | INTF_CFG_ACTIVE_V_EN;
	int r;

	/* Firmware leaves BIT(23) set and Linux preserves it across modesets. */
	dpu_block_write(dpu, base, INTF_CONFIG, BIT(23));
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, base + INTF_CONFIG) == (BIT(23) | active),
	      "interface timing keeps configuration fields it does not own");
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	dpu_block_write(dpu, base, INTF_CONFIG, 0);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, base + INTF_CONFIG) == active,
	      "interface timing does not invent unowned configuration fields");
	return r ? r : dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
}

static int peer_tests(struct bus_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0], *peer = &dpu->pipes[1];
	int r;

	pipe->split_peer = peer;
	peer->split_owner = pipe;
	pipe->single_intf_split = peer->single_intf_split = true;
	check(!dpu_output_bus_configure(pipe, 2) && peer->pixels_per_clock == 2,
	      "both mixer pipes share their single interface bus width");
	peer->mode_on = true;
	check(dpu_output_bus_configure(pipe, 1) == EBUSY && pipe->pixels_per_clock == 2 &&
	      peer->pixels_per_clock == 2, "an active peer prevents partial bus reconfiguration");
	peer->mode_on = false;
	peer->crtc.enabled = true;
	check(dpu_output_bus_configure(pipe, 1) == EBUSY,
	      "retained CRTC ownership prevents a bus width change after a failed stop");
	peer->crtc.enabled = false;
	peer->frame_pending = true;
	check(dpu_output_bus_configure(pipe, 1) == EBUSY,
	      "pending peer DMA prevents a bus width change");
	peer->frame_pending = false;
	peer->stop_pending = true;
	check(dpu_output_bus_configure(pipe, 1) == EBUSY,
	      "an unfinished peer stop prevents a bus width change");
	peer->stop_pending = false;
	check(dpu_output_bus_configure(peer, 1) == EINVAL &&
	      dpu_output_bus_configure(pipe, 3) == EINVAL,
	      "reject secondary-owner and unsupported bus width requests");
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_MASTER, UINT32_MAX);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x34000 + INTF_HSYNC_CTL) == ((1100U << 16) | 22),
	      "two mixers feeding one wide interface do not halve its timing twice");
	check(!r && !dpu_read(dpu, dpu->variant->ctl[0] + CTL_INTF_MASTER),
	      "two mixers feeding one interface remain a solo interface role");
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	pipe->single_intf_split = peer->single_intf_split = false;
	pipe->intf_type = peer->intf_type = QCOM_DPU_INTF_DSI;
	pipe->intf_id = 1;
	peer->intf_id = 2;
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_MASTER, UINT32_MAX);
	dpu_block_write(dpu, dpu->variant->ctl[1], CTL_INTF_ACTIVE, 0);
	dpu_block_write(dpu, dpu->variant->ctl[1], CTL_INTF_MASTER, 0);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, dpu->variant->ctl[0] + CTL_INTF_MASTER) == BIT(1) &&
	      dpu_read(dpu, dpu->variant->ctl[0] + CTL_INTF_ACTIVE) == (BIT(1) | BIT(2)) &&
	      !dpu_read(dpu, dpu->variant->ctl[1] + CTL_INTF_MASTER) &&
	      !dpu_read(dpu, dpu->variant->ctl[1] + CTL_INTF_ACTIVE),
	      "a bonded pair drives both interfaces from the owner CTL with the primary as master");
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	pipe->single_intf_split = peer->single_intf_split = true;
	pipe->intf_type = peer->intf_type = QCOM_DPU_INTF_DP;
	pipe->intf_id = peer->intf_id = 0;
	peer->bound = false;
	check(dpu_output_bus_configure(pipe, 1) == EINVAL && pipe->pixels_per_clock == 2,
	      "an incomplete peer binding cannot partially update the owner");
	peer->bound = true;
	return 0;
}

static int qcom_dpu_bus_selftest(void)
{
	struct bus_fixture *fixture;
	int r;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	fixture->registers = zalloc(dpu_v12_0_sm8750.maximum_offset + 4);
	if (!fixture->registers) {
		free(fixture);
		return ENOMEM;
	}
	passed = failed = 0;
	strlcpy(fixture->dev.id, "dpu-dp-bus-fixture", sizeof(fixture->dev.id));
	fixture->dpu.dev = &fixture->dev;
	fixture->dpu.base = fixture->registers;
	fixture->dpu.variant = &dpu_v12_0_sm8750;
	spinlock_init(&fixture->dpu.irq_lock);
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dpu_pipe *pipe = &fixture->dpu.pipes[i];

		pipe->dpu = &fixture->dpu;
		pipe->crtc.private = pipe;
		pipe->active_dma = UINT64_MAX;
		pipe->bound = pipe->video_mode = true;
		pipe->intf_type = QCOM_DPU_INTF_DP;
	}
	fixture->pixel_hw = (clk_hw) {
		.name = "dp-bus-pixel", .ops = &pixel_ops, .private = fixture,
	};
	fixture->pixel = (clk) { .hw = &fixture->pixel_hw };
	fixture->dp.dev = &fixture->dev;
	fixture->dp.variant = &fixture->variant;
	fixture->dp.bridge.private = &fixture->dp;
	fixture->dp.pixel_clock = &fixture->pixel;
	fixture->dp.selected_rate_khz = 540000;
	fixture->dp.selected_lanes = 4;
	fixture->dp.source_lanes = 4;
	fixture->dp.source_max_rate_khz = 540000;
	for (unsigned int i = 0; i < 4; i++)
		fixture->dp.lane_map[i] = i;
	fixture->dp.link_regs = (qcom_dp_region) {
		.base = (uint8_t *)fixture->link, .length = sizeof(fixture->link),
	};
	fixture->dp.p0 = (qcom_dp_region) {
		.base = (uint8_t *)fixture->p0, .length = sizeof(fixture->p0),
	};
	r = timing_tests(fixture);
	if (!r)
		r = polarity_tests(fixture);
	if (!r)
		r = config_tests(fixture);
	if (!r)
		r = peer_tests(fixture);
	for (unsigned int i = 0; i < 2; i++) {
		if (fixture->dpu.pipes[i].mode_on &&
		    dpu_crtc_ops.atomic_disable_checked(&fixture->dpu.pipes[0].crtc)) {
			retained = fixture;
			return EBUSY;
		}
	}
	free(fixture->registers);
	free(fixture);
	log_info("Qualcomm DP bus self test done: %u passed, %u failed", passed, failed);
	return r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_bus, "qcom-dpu", "Qualcomm DP interface bus timing",
			 qcom_dpu_bus_selftest, SELFTEST_DEFAULT);
