// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dpu-route-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/fetch.h"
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

/* A scanout left fetching through tables the next IOMMU attach replaces. */
struct stop_regs {
	uint8_t *mdp, *vbif;
};

static void stage_firmware_scanout(const qcom_dpu_variant *v, struct stop_regs *regs, bool engines)
{
	for (unsigned int i = 0; i < v->pipe_count; i++) {
		uint32_t ctl = v->ctl[i];

		mmio_write32(regs->mdp + ctl + CTL_FETCH_PIPE_ACTIVE, 0xffffU);
		mmio_write32(regs->mdp + ctl + CTL_PIPE_ACTIVE, 0xffffU);
		mmio_write32(regs->mdp + ctl + CTL_LAYER_EXT_BASE + v->lm_id[i] * 4U, 0x9U);
		mmio_write32(regs->mdp + ctl + CTL_FLUSH, 0);
		if (v->core_major >= 12 && v->lm[i]) {
			/* the firmware's SSPP selected as background and in every stage */
			mmio_write32(regs->mdp + ctl + CTL_LAYER_ACTIVE, BIT(2));
			mmio_write32(regs->mdp + v->lm[i] + LM_BG_SRC_SEL_V12, 0x1U);
			for (unsigned int stage = 0; stage < LM_BLEND_STAGE_COUNT_V12; stage++)
				mmio_write32(regs->mdp + v->lm[i] + LM_BLEND0_BASE_V12 +
					     stage * LM_BLEND0_STRIDE_V12 + LM_BLEND_FG_SRC_SEL_V12, 0x1U);
		}
	}
	for (unsigned int i = 1; i <= 2; i++)
		mmio_write32(regs->mdp + v->intf[i] + INTF_TIMING_ENGINE_EN, engines ? 1U : 0U);
}

static bool fetches_released(const qcom_dpu_variant *v, struct stop_regs *regs)
{
	for (unsigned int i = 0; i < v->pipe_count; i++) {
		uint32_t ctl = v->ctl[i], flush = mmio_read32(regs->mdp + ctl + CTL_FLUSH);

		if (mmio_read32(regs->mdp + ctl + CTL_FETCH_PIPE_ACTIVE) ||
		    !(flush & CTL_FLUSH_MASK_CTL) || (flush & CTL_FLUSH_INTF_GROUP) ||
		    (dpu_sspp_flush_bit(v->sspp_id[i]) && !(flush & dpu_sspp_flush_bit(v->sspp_id[i]))))
			return false;
		if (v->core_major >= 12 ? mmio_read32(regs->mdp + ctl + CTL_PIPE_ACTIVE) != 0 :
		    mmio_read32(regs->mdp + ctl + CTL_LAYER_EXT_BASE + v->lm_id[i] * 4U) != 0)
			return false;
		if (v->core_major >= 12 && v->lm[i]) {
			/* no mixer may still name a firmware SSPP */
			if (mmio_read32(regs->mdp + ctl + CTL_LAYER_ACTIVE) ||
			    mmio_read32(regs->mdp + v->lm[i] + LM_BG_SRC_SEL_V12) != LM_SRC_SEL_RESET_V12)
				return false;
			for (unsigned int stage = 0; stage < LM_BLEND_STAGE_COUNT_V12; stage++)
				if (mmio_read32(regs->mdp + v->lm[i] + LM_BLEND0_BASE_V12 +
						stage * LM_BLEND0_STRIDE_V12 + LM_BLEND_FG_SRC_SEL_V12) !=
				    LM_SRC_SEL_RESET_V12)
					return false;
		}
	}
	return true;
}

static void run_stop_fetch(const qcom_dpu_variant *v)
{
	const uint32_t running = BIT(1) | BIT(2);
	struct stop_regs regs = {
		.mdp = zalloc(v->maximum_offset + 4),
		.vbif = v->fetch ? zalloc(v->fetch->vbif_size) : NULL,
	};
	uint32_t xins = 0;

	if (!regs.mdp || (v->fetch && !regs.vbif)) {
		check(false, "allocate DPU and VBIF register models");
		goto out;
	}
	if (v->fetch) {
		for (unsigned int i = 0; i < v->pipe_count; i++)
			if (v->fetch->sspp_mask & BIT(v->sspp_id[i]))
				xins |= BIT(v->fetch->xin[i]);
		/* Halt acknowledged: the fetch is confirmed stopped. */
		stage_firmware_scanout(v, &regs, true);
		mmio_write32(regs.vbif + VBIF_XIN_HALT_CTRL1, xins);
		check(!dpu_stop_firmware_fetch(v, regs.mdp, regs.vbif, running) &&
		      fetches_released(v, &regs) &&
		      (mmio_read32(regs.vbif + VBIF_XIN_HALT_CTRL0) & xins) == xins,
		      "a firmware fetch leaves its mixers, flushed without its interfaces, then halts");
		check(dpu_takeover_halted_xins == xins,
		      "the halted fetch clients are recorded for the fetch setup to release");
		dpu_takeover_halted_xins = 0;
		check(mmio_read32(regs.mdp + v->intf[1] + INTF_TIMING_ENGINE_EN) == 1U &&
		      mmio_read32(regs.mdp + v->intf[2] + INTF_TIMING_ENGINE_EN) == 1U,
		      "stopping the fetch keeps the interfaces and the panel link running");
		/* No acknowledgement: never reported as stopped. */
		stage_firmware_scanout(v, &regs, true);
		mmio_write32(regs.vbif + VBIF_XIN_HALT_CTRL0, 0);
		mmio_write32(regs.vbif + VBIF_XIN_HALT_CTRL1, 0);
		check(dpu_stop_firmware_fetch(v, regs.mdp, regs.vbif, running) == ETIMEDOUT,
		      "an unacknowledged fetch halt times out");
		dpu_takeover_halted_xins = 0;
	}
	/* Without a halt, only frames passing confirm it. */
	stage_firmware_scanout(v, &regs, true);
	check(dpu_stop_firmware_fetch(v, regs.mdp, NULL, running) == ETIMEDOUT,
	      "frames that never pass leave the fetch unconfirmed");
	/* Command mode (no timing engine counting) gives no frames to wait for. */
	stage_firmware_scanout(v, &regs, false);
	check(dpu_stop_firmware_fetch(v, regs.mdp, NULL, running) == ETIMEDOUT,
	      "a command-mode fetch without a halt acknowledgement is never reported stopped");
	if (v->fetch) {
		stage_firmware_scanout(v, &regs, false);
		mmio_write32(regs.vbif + VBIF_XIN_HALT_CTRL0, 0);
		mmio_write32(regs.vbif + VBIF_XIN_HALT_CTRL1, xins);
		check(!dpu_stop_firmware_fetch(v, regs.mdp, regs.vbif, running) && fetches_released(v, &regs),
		      "a command-mode fetch is confirmed stopped by its halt acknowledgement");
	}
out:
	free(regs.vbif);
	free(regs.mdp);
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
	run_stop_fetch(&dpu_v12_0_sm8750);
	run_stop_fetch(&dpu_v9_0_sm8550);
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
