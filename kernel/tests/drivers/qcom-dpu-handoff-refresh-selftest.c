// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * A command-mode handoff stops firmware TE autorefresh around its rebinding,
 * commits with autorefresh off and one last frame, and every handoff leaves
 * no display interrupt enabled or latched.
 */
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
#define REFRESH_FIRMWARE    (BIT(31) | 5U)
#define REFRESH_SOURCE      0x5a5a0000U
/* Autorefresh status word: SDE reads any nonzero value as busy. Not bit 0 here. */
#define REFRESH_STATUS      0x2c0U
#define REFRESH_BUSY        BIT(4)

/* SM8750 interrupt registers as Linux DPU names them, relative to the MDP. */
static const struct {
	uint32_t enable, clear;
	unsigned int group;
} irq_blocks[] = {
	{ 0x010, 0x018, 0 },     /* MDP_SSPP_TOP0_INTR */
	{ 0x008, 0x02c, 0 },     /* MDP_SSPP_TOP0_INTR2 */
	{ 0x01c, 0x024, 0 },     /* MDP_SSPP_TOP0_HIST_INTR */
	{ 0x35800, 0x35808, 1 }, /* MDP_INTF1_TEAR_INTR */
	{ 0x36800, 0x36808, 1 }, /* MDP_INTF2_TEAR_INTR */
	{ 0x341c0, 0x341c8, 2 }, /* MDP_INTF0_INTR */
	{ 0x351c0, 0x351c8, 2 }, /* MDP_INTF1_INTR */
	{ 0x361c0, 0x361c8, 2 }, /* MDP_INTF2_INTR */
	{ 0x371c0, 0x371c8, 2 }, /* MDP_INTF3_INTR */
};

static const unsigned int legacy_top_enable[] = {
	DPU_TOP_INTR_EN, DPU_TOP_INTR2_EN, DPU_TOP_HIST_INTR_EN,
};
static const unsigned int legacy_top_status[] = {
	DPU_TOP_INTR_STATUS, DPU_TOP_INTR2_STATUS, DPU_TOP_HIST_INTR_STATUS,
};
static const unsigned int legacy_top_clear[] = {
	DPU_TOP_INTR_CLEAR, DPU_TOP_INTR2_CLEAR, DPU_TOP_HIST_INTR_CLEAR,
};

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
	/* autorefresh status: busy for this many polls once it is off, or forever */
	unsigned int busy_polls;
	bool busy_stuck;
	/* kicks start, but their PP done never comes */
	bool drop_done;
	/* what the hardware model saw, in order */
	unsigned int kicks, kicks_refreshing, kicks_busy, stops, stops_rebound, stops_attached;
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
	struct dpu_irq frame;
	const struct dpu_irq_regs *bank;

	complete(&f->worker_ready);
	selftest_wait_while_state(!__atomic_load_n(&f->stop_worker, __ATOMIC_ACQUIRE),
		"stop_worker=0 frame_pending=%u", (unsigned int)pipe->frame_pending) {
		uint32_t line = reg(f, REFRESH_INTF + REFRESH_LINE_COUNT);
		uint32_t refresh = reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH);
		uint32_t busy = reg(f, REFRESH_INTF + REFRESH_STATUS);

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
			frame = dpu_frame_irq(pipe);
			bank = dpu_irq_bank(dpu, frame.bank);
			if (reg(f, ctl + CTL_START) & 1U) {
				f->kicks++;
				if (!f->first_kick)
					f->first_kick = ++f->events;
				if (refresh & BIT(31))
					f->kicks_refreshing++;
				if (busy || (line && line < mode.vdisplay))
					f->kicks_busy++;
			}
			dpu_block_write(dpu, ctl, CTL_FLUSH, 0);
			dpu_block_write(dpu, ctl, CTL_START, 0);
			/* PP done for a command pipe, vsync for a video one */
			if (bank && !__atomic_load_n(&f->drop_done, __ATOMIC_ACQUIRE)) {
				dpu_write(dpu, bank->status, BIT(frame.bit));
				(void)dpu_irq_handler(0, dpu);
				/* RAM does not clear the status on write. */
				dpu_write(dpu, bank->status, 0);
			}
		}
		/* the transfer autorefresh started ends a few polls after it is off */
		if (busy && !(refresh & BIT(31)) && !__atomic_load_n(&f->busy_stuck, __ATOMIC_ACQUIRE)) {
			if (f->busy_polls)
				f->busy_polls--;
			else
				dpu_block_write(dpu, REFRESH_INTF, REFRESH_STATUS, 0);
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
	f->kicks = f->kicks_refreshing = f->kicks_busy = 0;
	f->stops = f->stops_rebound = f->stops_attached = 0;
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

/*
 * Firmware and this kernel enabled every interrupt bit and nothing was
 * cleared. The handoff stop must mask each block, then clear it, and write
 * nothing else: the scanout and its autorefresh stay as committed.
 */
static void irq_quiesce_case(struct refresh_fixture *f, const char *label)
{
	qcom_dpu *dpu = &f->dpu;
	size_t size = dpu->length;
	uint32_t saved[ARRAY_SIZE(irq_blocks)];
	bool groups[3] = { true, true, true };
	uint8_t *before = malloc(size);
	char message[160];
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(irq_blocks); i++) {
		saved[i] = reg(f, irq_blocks[i].enable);
		dpu_write(dpu, irq_blocks[i].enable, UINT32_MAX);
		dpu_write(dpu, irq_blocks[i].clear, 0);
	}
	if (before)
		memcpy(before, f->registers, size);
	r = dpu_handoff_stop(dpu);
	for (unsigned int i = 0; i < ARRAY_SIZE(irq_blocks); i++) {
		uint32_t enable = irq_blocks[i].enable, clear = irq_blocks[i].clear;

		if (reg(f, enable) || reg(f, clear) != UINT32_MAX)
			groups[irq_blocks[i].group] = false;
		if (before) {
			memcpy(before + enable, f->registers + enable, 4);
			memcpy(before + clear, f->registers + clear, 4);
		}
	}
	snprintf(message, sizeof(message), "%s handoff stop masks and clears the MDP top banks", label);
	check(!r && groups[0], message);
	snprintf(message, sizeof(message), "%s handoff stop masks and clears both INTF tear banks", label);
	check(!r && groups[1], message);
	snprintf(message, sizeof(message), "%s handoff stop masks and clears every INTF interrupt block",
		 label);
	check(!r && groups[2], message);
	snprintf(message, sizeof(message), "%s handoff stop writes nothing but interrupt registers", label);
	check(before && !memcmp(before, f->registers, size), message);
	for (unsigned int i = 0; i < ARRAY_SIZE(irq_blocks); i++) {
		dpu_write(dpu, irq_blocks[i].enable, saved[i]);
		dpu_write(dpu, irq_blocks[i].clear, 0);
	}
	free(before);
}

static bool legacy_intfs_quiet(qcom_dpu *dpu)
{
	for (unsigned int i = 0; i < dpu->variant->intf_count &&
	     i < ARRAY_SIZE(dpu->variant->intf); i++) {
		uint32_t base = dpu->variant->intf[i];

		if (base && (dpu_read(dpu, base + INTF_INTR_EN) ||
			     dpu_read(dpu, base + INTF_INTR_CLEAR) != UINT32_MAX))
			return false;
	}
	return true;
}

static bool legacy_top_irqs_quiet(qcom_dpu *dpu)
{
	for (unsigned int i = 0; i < 3; i++) {
		if (dpu_read(dpu, legacy_top_enable[i]) ||
		    dpu_read(dpu, legacy_top_clear[i]) != UINT32_MAX)
			return false;
	}
	return true;
}

/* Legacy DPU catalogs also have TOP2, HIST and per-interface interrupt blocks. */
static void legacy_irq_case(const qcom_dpu_variant *variant)
{
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	size_t length = variant->maximum_offset + sizeof(uint32_t);
	uint8_t *registers;
	bool raised = false;
	char message[160];

	snprintf(message, sizeof(message), "allocate the %s DPU fixture", variant->name);
	check(dpu != NULL, message);
	if (!dpu)
		return;
	dpu->variant = variant;
	for (unsigned int i = 0; i < variant->intf_count && i < ARRAY_SIZE(variant->intf); i++)
		if (variant->intf[i])
			length = MAX(length, (size_t)variant->intf[i] + INTF_INTR_CLEAR + sizeof(uint32_t));
	registers = zalloc(length);
	snprintf(message, sizeof(message),
		 "allocate the %s DPU resource including its TOP2, HIST and INTF interrupt blocks",
		 variant->name);
	check(registers != NULL, message);
	if (!registers) {
		free(dpu);
		return;
	}
	dpu->base = registers;
	dpu->length = length;
	for (unsigned int i = 0; i < 3; i++) {
		dpu_write(dpu, legacy_top_enable[i], BIT(0));
		dpu_write(dpu, legacy_top_status[i], BIT(0));
		dpu_write(dpu, legacy_top_clear[i], 0);
		raised = true;
	}
	for (unsigned int i = 0; i < variant->intf_count && i < ARRAY_SIZE(variant->intf); i++) {
		uint32_t base = variant->intf[i];

		if (!base)
			continue;
		dpu_write(dpu, base + INTF_INTR_EN, BIT(0));
		dpu_write(dpu, base + INTF_INTR_STATUS, BIT(0));
		dpu_write(dpu, base + INTF_INTR_CLEAR, 0);
		raised = true;
	}
	dpu_irq_handoff_from_firmware(dpu);
	snprintf(message, sizeof(message),
		 "%s firmware handoff retires TOP2, HIST and per-INTF interrupts", variant->name);
	check(raised && dpu->irq_consumed && legacy_top_irqs_quiet(dpu) && legacy_intfs_quiet(dpu),
	      message);
	for (unsigned int i = 0; i < 3; i++) {
		dpu_write(dpu, legacy_top_enable[i], BIT(0));
		dpu_write(dpu, legacy_top_status[i], BIT(0));
		dpu_write(dpu, legacy_top_clear[i], 0);
	}
	for (unsigned int i = 0; i < variant->intf_count && i < ARRAY_SIZE(variant->intf); i++) {
		uint32_t base = variant->intf[i];

		if (!base)
			continue;
		dpu_write(dpu, base + INTF_INTR_EN, BIT(0));
		dpu_write(dpu, base + INTF_INTR_STATUS, BIT(0));
		dpu_write(dpu, base + INTF_INTR_CLEAR, 0);
	}
	dpu_irq_quiesce(dpu);
	snprintf(message, sizeof(message),
		 "%s outgoing handoff clears TOP2, HIST and per-INTF interrupt blocks", variant->name);
	check(legacy_top_irqs_quiet(dpu) && legacy_intfs_quiet(dpu), message);
	free(registers);
	free(dpu);
}
/*
 * Autorefresh still runs a transfer when commit starts. As Linux: TE detached,
 * enable cleared with the frame count kept, the line count waited out, TE
 * attached again; then the status word reads zero and the frame goes once.
 */
static int commit_case(struct refresh_fixture *f, void *prepared)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	uint64_t frames = pipe->frame_events;
	int r;

	dpu_block_write(dpu, REFRESH_INTF, INTF_TE_AUTOREFRESH, BIT(31) | 1U);
	f->busy_polls = 3;
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_STATUS, REFRESH_BUSY);
	f->kicks = f->kicks_refreshing = f->kicks_busy = 0;
	f->stops = f->stops_rebound = f->stops_attached = 0;
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, mode.vdisplay / 2U);
	r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
	check(!r && reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) == 1U,
	      "commit clears the autorefresh enable and keeps its frame count");
	check(!r && f->stops == 1 && !f->stops_attached &&
	      (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE),
	      "commit detaches the external TE until the transfer ends, then attaches it");
	check(!r && !f->kicks_busy && !f->kicks_refreshing && !reg(f, REFRESH_INTF + REFRESH_STATUS),
	      "commit waits for the line count and the whole status word before its last kick");
	check(!r && f->kicks == 1 && !pipe->frame_pending && pipe->frame_events > frames,
	      "commit sends exactly one last frame and waits until it is done");
	check(!r && (reg(f, REFRESH_INTF + INTF_TE_ENABLE) & 1U),
	      "commit leaves the interface TE configured");
	return r;
}

static int drained(struct refresh_fixture *f, mm_pinned_region *memory, void **prepared)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[REFRESH_PIPE];
	int r = prepare(f, memory, prepared);

	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, *prepared);
	if (r) {
		finish(f, *prepared);
		*prepared = NULL;
	}
	return r;
}

/* A status that never clears: no kick over it; the handoff fails closed. */
static int stuck_commit_case(struct refresh_fixture *f, mm_pinned_region *memory)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	void *prepared = NULL;
	int r, last;

	r = drained(f, memory, &prepared);
	if (r)
		return r;
	__atomic_store_n(&f->busy_stuck, true, __ATOMIC_RELEASE);
	dpu_block_write(dpu, REFRESH_INTF, INTF_TE_AUTOREFRESH, BIT(31) | 1U);
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_STATUS, REFRESH_BUSY);
	f->kicks = 0;
	last = dpu_handoff_last_frame(pipe);
	r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
	check(last == ETIMEDOUT && r == ETIMEDOUT && !f->kicks &&
	      !(reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)),
	      "a busy status that never clears fails the handoff and stays off");
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_STATUS, 0);
	__atomic_store_n(&f->busy_stuck, false, __ATOMIC_RELEASE);
	finish(f, prepared);
	check(!(reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)),
	      "rolling back a failed command handoff does not restore autorefresh");
	r = 0;

	/* the last kick starts but never completes */
	r = drained(f, memory, &prepared);
	if (r)
		return r;
	__atomic_store_n(&f->drop_done, true, __ATOMIC_RELEASE);
	f->kicks = 0;
	last = dpu_handoff_last_frame(pipe);
	check(last == ETIMEDOUT && f->kicks == 1 && !pipe->frame_pending,
	      "a last frame that never completes is reported and not left pending");
	__atomic_store_n(&f->drop_done, false, __ATOMIC_RELEASE);
	finish(f, prepared);
	return 0;
}

/* The line count never reaches the idle range: commit must fail with refresh off. */
static int stuck_line_commit_case(struct refresh_fixture *f, mm_pinned_region *memory)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	void *prepared = NULL;
	int r;

	r = drained(f, memory, &prepared);
	if (r)
		return r;
	__atomic_store_n(&f->stuck, true, __ATOMIC_RELEASE);
	dpu_block_write(dpu, REFRESH_INTF, INTF_TE_AUTOREFRESH, BIT(31) | 1U);
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, mode.vdisplay / 2U);
	r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
	check(r == ETIMEDOUT && !(reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)),
	      "a line count that never becomes idle fails commit and disables autorefresh");
	__atomic_store_n(&f->stuck, false, __ATOMIC_RELEASE);
	dpu_block_write(dpu, REFRESH_INTF, REFRESH_LINE_COUNT, 0);
	finish(f, prepared);
	check(!(reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)),
	      "rollback after a line-count timeout keeps autorefresh disabled");
	return 0;
}

/* A video pipe hands over exactly as before: commit writes no register. */
static int video_case(struct refresh_fixture *f, mm_pinned_region *memory)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[REFRESH_PIPE];
	size_t size = dpu->variant->maximum_offset + 4;
	uint8_t *before = malloc(size);
	void *prepared = NULL;
	int r, stopped;

	if (!before)
		return ENOMEM;
	pipe->video_mode = true;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && pipe->mode_on, "enable the same interface as a video pipe");
	if (!r)
		r = prepare(f, memory, &prepared);
	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, prepared);
	check(!r && pipe->handoff_bound && source_address(f) == (uint32_t)mm_pinned_phys(memory),
	      "drain rebinds the video source to the retained frame");
	if (!r) {
		uint32_t ctl = dpu->variant->ctl[REFRESH_PIPE];
		uint64_t events = pipe->frame_events;

		/* A frame push rewrites these write-only triggers: poison them. */
		dpu_block_write(dpu, ctl, CTL_INTF_FLUSH, 0);
		dpu_block_write(dpu, ctl, CTL_DSC_FLUSH, 0);
		for (unsigned int i = 0; i < ARRAY_SIZE(irq_blocks); i++)
			dpu_write(dpu, irq_blocks[i].clear, 0);
		memcpy(before, f->registers, size);
		f->kicks = 0;
		r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
		check(!r && !memcmp(before, f->registers, size) && !f->kicks &&
		      pipe->frame_events == events,
		      "a video handoff commit writes no DPU register and pushes no frame");
	}
	if (!r)
		irq_quiesce_case(f, "video");
	finish(f, prepared);
	if (pipe->mode_on) {
		stopped = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
		if (!r)
			r = stopped;
	}
	pipe->video_mode = false;
	free(before);
	return r;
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
		r = commit_case(f, prepared);
	if (!r)
		irq_quiesce_case(f, "command");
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
	if (!r)
		r = stuck_commit_case(f, memory);
	if (r)
		goto stop;
	if (!r)
		r = stuck_line_commit_case(f, memory);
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
	      !(reg(f, REFRESH_INTF + INTF_TE_AUTOREFRESH) & BIT(31)) &&
	      (reg(f, REFRESH_INTF + INTF_TE_SYNC_CONFIG) & PP_VSYNC_EXTERNAL_TE),
	      "a transfer that never ends fails the drain and leaves autorefresh disabled");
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
	if (!r)
		r = video_case(f, memory);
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
	dpu->length = dpu->variant->maximum_offset + 4;
	f->registers = zalloc(dpu->length);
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
	if (!r)
		legacy_irq_case(&dpu_v6_3_sm6115);
	if (!r)
		legacy_irq_case(&dpu_v13_0_kaanapali);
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
