// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dpu-route-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include <kernel/tests/selftest.h>
#include <stdlib.h>

static unsigned int passed, failed;

static void check(bool ok, const char *message)
{
	if (ok)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int run_route(const qcom_dpu_variant *variant, bool shared)
{
	display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	qcom_dpu_pipe *pipe;
	uint32_t old, other, remaining = shared ? BIT(3) : 0;
	int r;

	if (!dpu)
		return ENOMEM;
	dpu->base = zalloc(variant->maximum_offset + 4);
	if (!dpu->base) {
		free(dpu);
		return ENOMEM;
	}
	dpu->variant = variant;
	spinlock_init(&dpu->irq_lock);
	for (unsigned int i = 0; i < variant->pipe_count; i++)
		dpu->pipes[i].dpu = dpu;
	pipe = &dpu->pipes[0];
	pipe->bound = pipe->video_mode = pipe->firmware_adopted = true;
	pipe->intf_type = QCOM_DPU_INTF_DP;
	pipe->pixels_per_clock = 2;
	pipe->crtc.private = pipe;
	old = variant->ctl[variant->pipe_count - 1];
	other = variant->ctl[1];
	dpu_block_write(dpu, old, CTL_INTF_ACTIVE, BIT(0) | remaining);
	dpu_block_write(dpu, old, CTL_INTF_MASTER, BIT(0) | remaining);
	dpu_block_write(dpu, old, CTL_FETCH_PIPE_ACTIVE, BIT(0));
	dpu_block_write(dpu, old, CTL_PIPE_ACTIVE, BIT(0));
	dpu_block_write(dpu, old, CTL_LAYER_ACTIVE, BIT(2));
	dpu_block_write(dpu, other, CTL_INTF_ACTIVE, BIT(1));
	dpu_block_write(dpu, other, CTL_FETCH_PIPE_ACTIVE, BIT(16));
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_firmware_route_valid(pipe),
	      "adopted output has one CTL owner before its first plane completion");
	check(dpu_read(dpu, old + CTL_INTF_ACTIVE) == remaining &&
	      dpu_read(dpu, old + CTL_INTF_MASTER) == remaining,
	      "adoption removes only the transferred interface and master bits");
	check(dpu_read(dpu, old + CTL_FETCH_PIPE_ACTIVE) == (shared ? BIT(0) : 0),
	      "an abandoned firmware CTL releases fetches while a shared CTL keeps them");
	if (variant->core_major >= 12)
		check(dpu_read(dpu, old + CTL_PIPE_ACTIVE) == (shared ? BIT(0) : 0) &&
		      dpu_read(dpu, old + CTL_LAYER_ACTIVE) == (shared ? BIT(2) : 0),
		      "abandoned v12 pipe and mixer resources retire together");
	check(dpu_read(dpu, other + CTL_INTF_ACTIVE) == BIT(1) &&
	      dpu_read(dpu, other + CTL_FETCH_PIPE_ACTIVE) == BIT(16),
	      "an unrelated output retains its interface and fetch resources");
	if (!r)
		dpu_crtc_ops.atomic_disable(&pipe->crtc);
	free(dpu->base);
	free(dpu);
	return r;
}

static int route_selftest(void)
{
	const qcom_dpu_variant *variants[] = { &dpu_v12_0_sm8750, &dpu_v9_0_sm8550 };
	int r;

	passed = failed = 0;
	check(!dpu_firmware_preserve_mask(NULL, BIT(0), 0),
	      "unknown video routes do not bypass the cold path");
	check(dpu_firmware_preserve_mask(NULL, BIT(0), BIT(1)) == (BIT(0) | BIT(1)),
	      "command-panel ownership survives without a DPU child catalog");
	for (unsigned int i = 0; i < ARRAY_SIZE(variants); i++) {
		check(!dpu_firmware_preserve_mask(variants[i], BIT(0), 0),
		      "DP firmware routes reset before native resource allocation");
		check(!dpu_firmware_preserve_mask(variants[i], BIT(0) | BIT(3), 0),
		      "multiple firmware DP outputs still take the cold path");
		check(dpu_firmware_preserve_mask(variants[i], BIT(1), 0) == BIT(1),
		      "a live DSI panel keeps its firmware state");
		check(dpu_firmware_preserve_mask(variants[i], BIT(0) | BIT(1), 0) ==
		      (BIT(0) | BIT(1)),
		      "mixed video outputs retain the live panel's shared MDSS state");
		check(dpu_firmware_preserve_mask(variants[i], BIT(0), BIT(1)) == (BIT(0) | BIT(1)),
		      "a command panel also protects the shared DP firmware route");
	}
	r = run_route(&dpu_v12_0_sm8750, false);
	if (!r)
		r = run_route(&dpu_v12_0_sm8750, true);
	if (!r)
		r = run_route(&dpu_v9_0_sm8550, false);
	if (!r)
		r = run_route(&dpu_v9_0_sm8550, true);
	log_info("DPU route self-test: %u passed, %u failed", passed, failed);
	return r ? r : failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dpu_route, "qcom-dpu-route", "DPU firmware route handoff",
			route_selftest, SELFTEST_DEFAULT);
