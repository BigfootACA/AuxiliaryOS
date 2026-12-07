// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dpu-events-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include <kernel/soc/cpu.h>
#include <kernel/task/handoff.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include <stdlib.h>
#include <platform.h>

struct dpu_events_fixture {
	qcom_dpu dpu;
	qcom_dpu_variant variant;
	display_pipeline pipeline;
	device dev;
	completion start;
	bool handled;
	bool notified, irq_released;
	bool undelivered_before, undelivered_after;
	int wait_result;
};

/* Runs where the IRQ handler has retired a frame but not yet reported it. */
static void waiter_in_notify(qcom_dpu *dpu, void *data)
{
	struct dpu_events_fixture *fixture = data;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];

	fixture->undelivered_before = __atomic_load_n(&pipe->frame_done_undelivered, __ATOMIC_ACQUIRE);
	fixture->wait_result = dpu_crtc_ops.atomic_wait(&pipe->crtc);
	fixture->undelivered_after = __atomic_load_n(&pipe->frame_done_undelivered, __ATOMIC_ACQUIRE);
}

static void before_notify(qcom_dpu *dpu, void *data)
{
	struct dpu_events_fixture *fixture = data;

	fixture->irq_released = !spinlock_locked(&dpu->irq_lock);
	__atomic_store_n(&fixture->notified, true, __ATOMIC_RELEASE);
}

static int dpu_events_worker(void *arg)
{
	struct dpu_events_fixture *fixture = arg;

	wait_for_completion(&fixture->start);
	fixture->handled = dpu_irq_handler(0, &fixture->dpu);
	return 0;
}

static int dpu_events_variant(const qcom_dpu_variant *variant,
			     unsigned int intf, unsigned int remote)
{
	struct dpu_events_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dpu_pipe *pipe;
	size_t size = MAX((size_t)variant->maximum_offset + 4, (size_t)0x81000);
	int result = 0;

	if (!fixture)
		return ENOMEM;
	fixture->dpu.base = zalloc(size);
	if (!fixture->dpu.base) {
		free(fixture);
		return ENOMEM;
	}
	fixture->variant = *variant;
	fixture->variant.pipe_count = 1;
	fixture->dpu.variant = &fixture->variant;
	fixture->dpu.dev = &fixture->dev;
	fixture->dpu.test_irq_notify = before_notify;
	fixture->dpu.test_irq_data = fixture;
	spinlock_init(&fixture->dpu.irq_lock);
	spinlock_init(&fixture->pipeline.lock);
	fixture->pipeline.initialized = true;
	pipe = &fixture->dpu.pipes[0];
	pipe->dpu = &fixture->dpu;
	pipe->bound = pipe->mode_on = true;
	pipe->intf_id = intf;
	pipe->intf_type = QCOM_DPU_INTF_DSI;
	pipe->crtc.pipeline = &fixture->pipeline;
	completion_init(&pipe->frame_done, "dpu-events-frame");
	for (unsigned int event = 0; event < 3; event++) {
		const struct dpu_irq_regs *regs;
		struct dpu_irq source;
		task *worker;
		uintn_t flags;
		bool observed = false, released = false;
		int r, worker_result;

		memzero(fixture->dpu.base, size);
		pipe->video_mode = event == 1;
		pipe->frame_pending = event == 2;
		pipe->frame_required = 1;
		pipe->frame_events = 0;
		pipe->crtc.vblank_count = 0;
		fixture->handled = false;
		fixture->notified = fixture->irq_released = false;
		completion_init(&fixture->start, "dpu-events-start");
		source = event == 2 ? dpu_frame_irq(pipe) : dpu_vblank_irq(pipe);
		regs = dpu_irq_bank(&fixture->dpu, source.bank);
		if (!regs || !dpu_irq_valid(&fixture->dpu, source)) {
			result = EINVAL;
			break;
		}
		dpu_write(&fixture->dpu, regs->status, BIT(source.bit));
		dpu_write(&fixture->dpu, regs->enable, BIT(source.bit));
		worker = task_create_kernel_ex("dpu-events-irq", dpu_events_worker,
					       fixture, TASK_PRIORITY_DEFAULT, false);
		if (!worker) {
			result = ENOMEM;
			break;
		}
		r = task_bind_cpu(worker, (int)remote);
		if (!r)
			r = task_start(worker);
		if (r) {
			task_free(worker);
			result = r;
			break;
		}
		flags = spinlock_lock_irqsave(&fixture->pipeline.lock);
		complete(&fixture->start);
		selftest_wait_while_state(!__atomic_load_n(&fixture->notified, __ATOMIC_ACQUIRE),
			"event=%u notified=%u handled=%u irq_released=%u",event,
			fixture->notified,fixture->handled,fixture->irq_released)
			cpu_relax();
		observed = (dpu_read(&fixture->dpu, regs->clear) & BIT(source.bit)) != 0;
		released = fixture->irq_released;
		/* Release the pipeline even on failure so the old path can finish. */
		spinlock_unlock_irqrestore(&fixture->pipeline.lock, flags);
		r = task_join(worker, &worker_result);
		if (r || worker_result || !observed || !released || !fixture->handled ||
		    pipe->frame_pending || pipe->crtc.vblank_count != (event != 2)) {
			log_error("FAIL: %s event %u holds IRQ lock across frame notification",
				  variant->name, event);
			result = r ?: EIO;
			break;
		}
	}
	if (!result) {
		const struct dpu_irq_regs *regs;
		struct dpu_irq source;

		memzero(fixture->dpu.base, size);
		pipe->video_mode = false;
		pipe->frame_pending = true;
		pipe->frame_required = 1;
		pipe->frame_events = 0;
		pipe->frame_done_undelivered = false;
		pipe->crtc.private = pipe;
		source = dpu_frame_irq(pipe);
		regs = dpu_irq_bank(&fixture->dpu, source.bank);
		if (!regs || !dpu_irq_valid(&fixture->dpu, source)) {
			result = EINVAL;
		} else {
			dpu_write(&fixture->dpu, regs->status, BIT(source.bit));
			dpu_write(&fixture->dpu, regs->enable, BIT(source.bit));
			fixture->dpu.test_irq_notify = waiter_in_notify;
			fixture->handled = dpu_irq_handler(0, &fixture->dpu);
			if (!fixture->handled || !fixture->undelivered_before || fixture->wait_result ||
			    fixture->undelivered_after || pipe->frame_done_undelivered) {
				log_error("FAIL: %s a waiter after the IRQ retired a frame leaves its completion unreported",
					  variant->name);
				result = EIO;
			}
		}
	}
	free(fixture->dpu.base);
	free(fixture);
	return result;
}

#define DPU_EVENTS_LATE_IRQ_MS 200U

static int dpu_events_late_worker(void *arg)
{
	struct dpu_events_fixture *fixture = arg;

	wait_for_completion(&fixture->start);
	task_msleep(DPU_EVENTS_LATE_IRQ_MS);
	fixture->handled = dpu_irq_handler(0, &fixture->dpu);
	return 0;
}

/* An output can stall for a while and still deliver its frame interrupt: the commit waiting for it must outlast the stall. */
static int dpu_events_late_irq(const qcom_dpu_variant *variant, unsigned int intf)
{
	struct dpu_events_fixture *fixture = zalloc(sizeof(*fixture));
	size_t size = MAX((size_t)variant->maximum_offset + 4, (size_t)0x81000);
	const struct dpu_irq_regs *regs;
	struct dpu_irq source;
	qcom_dpu_pipe *pipe;
	task *worker;
	int result = 0, r, worker_result;

	if (!fixture)
		return ENOMEM;
	fixture->dpu.base = zalloc(size);
	if (!fixture->dpu.base) {
		free(fixture);
		return ENOMEM;
	}
	fixture->variant = *variant;
	fixture->variant.pipe_count = 1;
	fixture->dpu.variant = &fixture->variant;
	fixture->dpu.dev = &fixture->dev;
	spinlock_init(&fixture->dpu.irq_lock);
	spinlock_init(&fixture->pipeline.lock);
	fixture->pipeline.initialized = true;
	pipe = &fixture->dpu.pipes[0];
	pipe->dpu = &fixture->dpu;
	pipe->bound = pipe->mode_on = true;
	pipe->intf_id = intf;
	pipe->intf_type = QCOM_DPU_INTF_DSI;
	pipe->crtc.pipeline = &fixture->pipeline;
	pipe->crtc.private = pipe;
	pipe->frame_pending = true;
	pipe->frame_required = 1;
	completion_init(&pipe->frame_done, "dpu-events-late-frame");
	completion_init(&fixture->start, "dpu-events-late-start");
	source = dpu_frame_irq(pipe);
	regs = dpu_irq_bank(&fixture->dpu, source.bank);
	if (!regs || !dpu_irq_valid(&fixture->dpu, source)) {
		result = EINVAL;
		goto out;
	}
	dpu_write(&fixture->dpu, regs->status, BIT(source.bit));
	dpu_write(&fixture->dpu, regs->enable, BIT(source.bit));
	worker = task_create_kernel_ex("dpu-late-irq", dpu_events_late_worker,
				       fixture, TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		result = ENOMEM;
		goto out;
	}
	r = task_start(worker);
	if (r) {
		task_free(worker);
		result = r;
		goto out;
	}
	complete(&fixture->start);
	r = dpu_crtc_ops.atomic_wait(&pipe->crtc);
	(void)task_join(worker, &worker_result);
	if (r || !fixture->handled || pipe->frame_pending) {
		log_error("FAIL: %s a frame interrupt %u ms late does not complete the commit waiting for it: r=%d",
			  variant->name, DPU_EVENTS_LATE_IRQ_MS, r);
		result = r ?: EIO;
	}
out:
	free(fixture->dpu.base);
	free(fixture);
	return result;
}

static int dpu_events_selftest(void)
{
	task *current = task_current();
	unsigned int local = cpu_get_current()->index;
	int saved, remote = -1, r, restored;

	for (unsigned int i = 0; i < ARRAY_SIZE(cpus_virt_map); i++)
		if (i != local && cpus_virt_map[i] && cpus_virt_map[i]->status == CPU_RUNNING) {
			remote = (int)i;
			break;
		}
	if (remote < 0) {
		log_debug("DPU frame lock self-test: skipped (one CPU)");
		return 0;
	}
	r = task_get_cpu_binding(current, &saved);
	if (r)
		return r;
	r = task_bind_cpu(current, (int)local);
	if (r)
		return r;
	r = dpu_events_variant(&dpu_v4_0_sdm845, 2, (unsigned int)remote);
	if (!r)
		r = dpu_events_variant(&dpu_v12_0_sm8750, 1, (unsigned int)remote);
	if (!r)
		r = dpu_events_late_irq(&dpu_v12_0_sm8750, 1);
	restored = task_bind_cpu(current, saved);
	if (!r)
		r = restored;
	if (!r)
		log_debug("DPU frame lock self-test: six event checks passed");
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_events, "qcom-dpu-events",
	"DPU frame notification lock order", dpu_events_selftest, SELFTEST_DEFAULT);
