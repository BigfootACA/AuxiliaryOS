// SPDX-License-Identifier: LGPL-3.0-or-later
/* A command-mode handoff stops firmware TE autorefresh around its rebinding. */
#define TAG "qcom-dpu-refresh-test"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include <kernel/tests/selftest.h>
#include <kernel/mm/pinned.h>
#include <kernel/interaction/display/display-handoff.h>
#include <stdio.h>
#include <stdlib.h>

#define REFRESH_PIPE        4U
#define REFRESH_INTF        0x35000U
#define REFRESH_LINE_COUNT  0x2b0U
#define REFRESH_TOP2_STATUS 0x00cU
#define REFRESH_PP4_DONE    BIT(30)
#define REFRESH_FIRMWARE    (BIT(31) | 5U)
#define REFRESH_SOURCE      0x5a5a0000U

struct refresh_fixture {
	qcom_dpu dpu;
	device dev;
	display_pipeline pipeline;
	uint8_t *registers;
	task *worker;
	completion worker_ready;
	bool stop_worker;
	/* the transfer the firmware started never finishes */
	bool stuck;
	/* what the hardware model saw, in order */
	unsigned int kicks, kicks_refreshing, stops, stops_rebound, stops_attached;
	unsigned int first_stop, first_kick, events;
};

static struct refresh_fixture *retained;
static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 1000,
	.hdisplay = 8,
	.hsync_start = 10,
	.hsync_end = 12,
	.htotal = 14,
	.vdisplay = 4,
	.vsync_start = 5,
	.vsync_end = 6,
	.vtotal = 8,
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

static uint32_t reg(struct refresh_fixture *f, uint32_t offset)
{
	return dpu_read(&f->dpu, offset);
}

static uint32_t source_address(struct refresh_fixture *f)
{
	return reg(f, f->dpu.variant->sspp[REFRESH_PIPE] + SSPP_SRC0_ADDR);
}

/* Models the interface: a firmware transfer in flight, CTL kicks and PP done. */
static int refresh_worker(void *arg)
{
	struct refresh_fixture *f = arg;
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	uint32_t ctl = dpu->variant->ctl[REFRESH_PIPE];

	complete(&f->worker_ready);
	selftest_wait_while_state(!__atomic_load_n(&f->stop_worker, __ATOMIC_ACQUIRE),
		"stop_worker=0 frame_pending=%u", (unsigned int)pipe->frame_pending) {
		uint32_t line = reg(f, REFRESH_INTF + REFRESH_LINE_COUNT);
		uint32_t refresh = reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH);

		if (line && !(refresh & BIT(31))) {
			/* autorefresh is off: the started transfer may now complete */
			f->stops++;
			if (!f->first_stop)
				f->first_stop = ++f->events;
			if (source_address(f) != REFRESH_SOURCE)
				f->stops_rebound++;
			if (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE)
				f->stops_attached++;
			if (!__atomic_load_n(&f->stuck, __ATOMIC_ACQUIRE))
				dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, 0);
		}
		if (pipe->frame_pending) {
			if (reg(f, ctl + CTL_START) & 1U) {
				f->kicks++;
				if (!f->first_kick)
					f->first_kick = ++f->events;
				if (refresh & BIT(31))
					f->kicks_refreshing++;
			}
			dpu_block_write(dpu, ctl, CTL_FLUSH, 0);
			dpu_block_write(dpu, ctl, CTL_START, 0);
			dpu_write(dpu, REFRESH_TOP2_STATUS, REFRESH_PP4_DONE);
			(void)dpu_irq_handler(0, dpu);
			/* RAM does not clear the status on write. */
			dpu_write(dpu, REFRESH_TOP2_STATUS, 0);
		}
		task_msleep(1);
	}
	return 0;
}

static int start_worker(struct refresh_fixture *f)
{
	int r;

	f->stop_worker = false;
	completion_init(&f->worker_ready, "dpu-refresh-worker");
	f->worker = task_create_kernel_ex("dpu-refresh", refresh_worker, f, TASK_PRIORITY_DEFAULT, false);
	if (!f->worker)
		return ENOMEM;
	r = task_start(f->worker);
	if (r) {
		task_free(f->worker);
		f->worker = NULL;
		return r;
	}
	return selftest_wait_completion(&f->worker_ready);
}

static int join_worker(struct refresh_fixture *f)
{
	int result, r;

	__atomic_store_n(&f->stop_worker, true, __ATOMIC_RELEASE);
	r = task_join(f->worker, &result);
	if (!r)
		f->worker = NULL;
	return r ? r : result;
}

/* Firmware left autorefresh running with a transfer halfway down the panel. */
static void firmware_refresh(struct refresh_fixture *f)
{
	qcom_dpu *dpu = &f->dpu;

	dpu_block_write(dpu, REFRESH_INTF, INTF_TE_AUTOREFRESH, REFRESH_FIRMWARE);
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, mode.vdisplay / 2U);
	dpu_block_write(dpu, dpu->variant->sspp[REFRESH_PIPE], SSPP_SRC0_ADDR, REFRESH_SOURCE);
	f->kicks = f->kicks_refreshing = f->stops = f->stops_rebound = f->stops_attached = 0;
	f->first_stop = f->first_kick = f->events = 0;
}

static int prepare(struct refresh_fixture *f, mm_pinned_region *memory, void **prepared)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[REFRESH_PIPE];
	display_handoff_frame frame = {
		.memory = memory,
		.mode = {
			.width = mode.hdisplay,
			.height = mode.vdisplay,
			.stride = mode.hdisplay * 4U,
			.format = FORMAT_BGRA8888,
		},
	};

	*prepared = NULL;
	return dpu_crtc_handoff_ops.prepare(&pipe->crtc, &pipe->timing, &frame, prepared);
}

static void finish(struct refresh_fixture *f, void *prepared)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[REFRESH_PIPE];

	if (!prepared)
		return;
	(void)dpu_crtc_handoff_ops.rollback(&pipe->crtc, prepared);
	dpu_crtc_handoff_ops.release(&pipe->crtc, prepared);
}

static int refresh_cases(struct refresh_fixture *f)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	mm_pinned_region *memory = mm_pinned_alloc(0);
	uint32_t handoff_address;
	void *prepared = NULL;
	int r;

	if (!memory)
		return ENOMEM;
	handoff_address = (uint32_t)mm_pinned_phys(memory);
	pipe->te_source = 1;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && pipe->mode_on && (reg(f, REFRESH_INTF + INTF_TE_ENABLE) & 1U) &&
	      (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE),
	      "enable a single-interface command pipe with interface TE");
	if (r || (r = start_worker(f)))
		goto out;

	/* drain, then commit */
	firmware_refresh(f);
	r = prepare(f, memory, &prepared);
	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, prepared);
	check(!r && pipe->handoff_bound && source_address(f) == handoff_address,
	      "drain rebinds the command source to the retained frame");
	check(f->stops == 1 && !f->stops_rebound && !f->stops_attached,
	      "autorefresh and the external TE stop before the source is rebound");
	check(f->kicks && !f->kicks_refreshing && f->first_stop && f->first_stop < f->first_kick,
	      "the in-flight transfer ends before the handoff frame is latched");
	check((reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)) == 0 &&
	      (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE),
	      "autorefresh stays off until commit and the external TE is attached again");
	if (!r)
		r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
	check(!r && reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) == (BIT(31) | 1U),
	      "commit arms autorefresh on the retained frame");
	finish(f, prepared);
	prepared = NULL;
	check(!pipe->handoff_bound && source_address(f) == REFRESH_SOURCE &&
	      reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) == REFRESH_FIRMWARE && !f->kicks_refreshing,
	      "rolling back a committed handoff latches the saved source, then restores autorefresh");
	if (r)
		goto stop;

	/* drain, then roll back */
	firmware_refresh(f);
	r = prepare(f, memory, &prepared);
	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, prepared);
	check(!r && pipe->handoff_bound && f->stops == 1 && !f->stops_rebound,
	      "a second drain quiesces the firmware autorefresh again");
	if (!r)
		r = dpu_crtc_handoff_ops.rollback(&pipe->crtc, prepared);
	check(!r && !pipe->handoff_bound && source_address(f) == REFRESH_SOURCE &&
	      reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) == REFRESH_FIRMWARE && !f->kicks_refreshing,
	      "rollback restores the saved source before the autorefresh snapshot");
	finish(f, prepared);
	prepared = NULL;
	if (r)
		goto stop;

	/* the firmware transfer never ends */
	firmware_refresh(f);
	__atomic_store_n(&f->stuck, true, __ATOMIC_RELEASE);
	r = prepare(f, memory, &prepared);
	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, prepared);
	__atomic_store_n(&f->stuck, false, __ATOMIC_RELEASE);
	check(r == ETIMEDOUT && !pipe->handoff_bound && !f->kicks &&
	      source_address(f) == REFRESH_SOURCE &&
	      reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) == REFRESH_FIRMWARE &&
	      (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE),
	      "a transfer that never ends fails the drain and leaves firmware autorefresh as it was");
	finish(f, prepared);
	prepared = NULL;
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, 0);
	r = r == ETIMEDOUT ? 0 : (r ? r : EIO);
stop:
	if (pipe->mode_on) {
		int stopped = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);

		if (!r)
			r = stopped;
	}
out:
	if (f->worker) {
		int joined = join_worker(f);

		if (!r)
			r = joined;
	}
	finish(f, prepared);
	mm_pinned_unref(memory);
	return r;
}

static int qcom_dpu_refresh_selftest(void)
{
	struct refresh_fixture *f;
	qcom_dpu *dpu;
	int r, cleanup;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	dpu = &f->dpu;
	dpu->variant = &dpu_v12_0_sm8750;
	f->registers = zalloc(dpu->variant->maximum_offset + 4);
	if (!f->registers) {
		free(f);
		return ENOMEM;
	}
	snprintf(f->dev.id, sizeof(f->dev.id), "dpu-refresh");
	dpu->dev = &f->dev;
	dpu->base = f->registers;
	dpu->vsync_rate = 19200000;
	spinlock_init(&dpu->irq_lock);
	f->pipeline.initialized = true;
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		qcom_dpu_pipe *part = &dpu->pipes[i];

		part->dpu = dpu;
		part->plane.private = part;
		part->crtc.private = part;
		part->crtc.pipeline = &f->pipeline;
		part->active_dma = UINT64_MAX;
		spinlock_init(&part->frame_lock);
		completion_init(&part->frame_done, "dpu-refresh-frame");
	}
	dpu->pipes[REFRESH_PIPE].bound = true;
	dpu->pipes[REFRESH_PIPE].intf_id = 1;
	passed = failed = 0;
	r = dma_set_mask_and_coherent(&f->dev, UINT32_MAX);
	if (!r)
		r = refresh_cases(f);
	cleanup = dpu_scanout_release(&dpu->pipes[REFRESH_PIPE]);
	if (cleanup || f->worker) {
		retained = f;
		return cleanup ?: EBUSY;
	}
	free(f->registers);
	free(f);
	log_info("Qualcomm DPU handoff autorefresh self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_refresh, "qcom-dpu-refresh",
			 "Qualcomm DPU command handoff TE autorefresh", qcom_dpu_refresh_selftest,
			 SELFTEST_DEFAULT);
