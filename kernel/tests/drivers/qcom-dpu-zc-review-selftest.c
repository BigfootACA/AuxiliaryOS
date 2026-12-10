/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-dpu-zc-review-test"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include <kernel/tests/selftest.h>
#include <stdio.h>
#include <stdlib.h>

struct review_fixture {
	qcom_dpu dpu;
	device dev;
	uint8_t *registers;
};

struct review_bo {
	gfx_bo *bo;
	void *cpu;
	dma_addr_t dma;
};

static unsigned int passed, failed;
static const display_timing review_mode = {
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

static int fixture_init(struct review_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;

	dpu->dev = &fixture->dev;
	dpu->variant = &dpu_v12_0_sm8750;
	dpu->vsync_rate = 19200000;
	fixture->registers = zalloc(dpu->variant->maximum_offset + 4);
	if (!fixture->registers)
		return ENOMEM;
	dpu->base = fixture->registers;
	spinlock_init(&dpu->irq_lock);
	snprintf(fixture->dev.id, sizeof(fixture->dev.id), "dpu-zc-review");
	if (dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX))
		return errno ?: EIO;
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		pipe->dpu = dpu;
		pipe->plane.private = pipe;
		pipe->crtc.private = pipe;
		pipe->active_dma = UINT64_MAX;
		spinlock_init(&pipe->frame_lock);
		completion_init(&pipe->frame_done, "dpu-zc-review-frame");
	}
	dpu->pipes[0].bound = true;
	dpu->pipes[0].video_mode = true;
	dpu->pipes[0].intf_id = 1;
	return 0;
}

static void fixture_cleanup(struct review_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];

	pipe->mode_on = false;
	pipe->frame_pending = false;
	pipe->stop_pending = false;
	(void)dpu_scanout_release(pipe);
	(void)dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	free(fixture->registers);
	fixture->registers = NULL;
}

static int review_bo_create(struct review_fixture *fixture, struct review_bo *result)
{
	const size_t size = 2U * 2U * 4U;
	int r;

	*result = (struct review_bo) { .dma = UINT64_MAX };
	result->cpu = dma_alloc_noncontiguous(&fixture->dev, size, &result->dma);
	if (!result->cpu)
		return errno ?: ENOMEM;
	r = gfx_bo_import_dma(&fixture->dev, result->cpu, result->dma, size,
				      2, 2, 8, FORMAT_BGRA8888, &result->bo);
	if (r) {
		dma_free_coherent(&fixture->dev, size, result->cpu, result->dma);
		*result = (struct review_bo) { .dma = UINT64_MAX };
		return r;
	}
	memset(result->cpu, 0x42, size);
	return 0;
}

static void review_bo_destroy(struct review_fixture *fixture, struct review_bo *buffer)
{
	const size_t size = 2U * 2U * 4U;

	if (buffer->bo)
		gfx_bo_put(buffer->bo);
	if (buffer->cpu)
		dma_free_coherent(&fixture->dev, size, buffer->cpu, buffer->dma);
	*buffer = (struct review_bo) { .dma = UINT64_MAX };
}

static display_layer_view review_layer(const struct review_bo *buffer)
{
	return (display_layer_view) {
		.buffer = buffer->bo->cpu,
		.bo = buffer->bo,
		.info = {
			.width = 2,
			.height = 2,
			.stride = 8,
			.buffer_size = 16,
			.format = FORMAT_BGRA8888,
			.state = { .visible = true, .opaque = true, .opacity = 255 },
		},
	};
}

static int review_map(gfx2d_engine *engine, gfx_bo *bo, bool write, void **mapping)
{
	(void)engine;
	(void)write;
	if (!bo || !bo->cpu || !mapping)
		return EINVAL;
	*mapping = bo->cpu;
	return 0;
}

static void review_unmap(gfx2d_engine *engine, gfx_bo *bo, bool write, void *mapping)
{
	(void)engine;
	(void)bo;
	(void)write;
	(void)mapping;
}

static const gfx2d_ops review_map_ops = {
	.map = review_map,
	.unmap = review_unmap,
};

static void clear_flush(struct review_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;

	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_FLUSH, 0);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_START, 0);
}

static void inject_vsync(struct review_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;

	dpu_write(dpu, DPU_TOP_INTR_STATUS, BIT(dpu_vsync_bit(dpu->pipes[0].intf_id)));
	(void)dpu_irq_handler(0, dpu);
	/* The RAM register model does not implement interrupt W1C side effects. */
	dpu_write(dpu, DPU_TOP_INTR_STATUS, 0);
}

static int direct_bind(struct review_fixture *fixture, struct review_bo *buffer,
			       display_layer_view *layer, display_layer_geometry geometry)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	dpu_plane_plan plan = { .layers = 1, .sizes = { 16 } };

	*layer = review_layer(buffer);
	layer->info.geometry = geometry;
	return dpu_scanout_bind_layers(pipe, layer, 1, &plan);
}

static int writable_map_test(struct review_fixture *fixture)
{
	struct review_bo buffer;
	display_layer_view layer;
	gfx2d_engine engine = { .name = "zc-review-write", .ops = &review_map_ops };
	void *mapping = NULL;
	int bind_r, map_r, cleanup_r;

	if (review_bo_create(fixture, &buffer))
		return ENOMEM;
	bind_r = direct_bind(fixture, &buffer, &layer, (display_layer_geometry) { 0 });
	map_r = bind_r ? bind_r : gfx2d_map_bo(&engine, buffer.bo, true, &mapping);
	log_info("qcom-dpu-zc-review: writable-map bind=%d map=%d expected=%d path=non-owner-write",
		 bind_r, map_r, EBUSY);
	check(!bind_r && map_r == EBUSY,
	      "a non-owner writable gfx2d map is rejected while DPU owns the BO");
	if (!map_r)
		gfx2d_unmap_bo(&engine, buffer.bo, true, mapping);
	cleanup_r = dpu_scanout_release(&fixture->dpu.pipes[0]);
	check(!cleanup_r, "writable-map negative test releases its scanout owner");
	review_bo_destroy(fixture, &buffer);
	return bind_r ?: cleanup_r;
}

static int geometry_gate_test(struct review_fixture *fixture)
{
	struct review_bo buffer;
	display_layer_view layer;
	int bind_r, cleanup_r;

	if (review_bo_create(fixture, &buffer))
		return ENOMEM;
	bind_r = direct_bind(fixture, &buffer, &layer,
		(display_layer_geometry) {
			.source_x = 1,
			.source_width = 1,
			.source_height = 2,
			.destination_width = 1,
			.destination_height = 2,
		});
	log_info("qcom-dpu-zc-review: geometry-bind=%d expected=%d path=non-identity",
		 bind_r, EINVAL);
	check(bind_r == EINVAL,
	      "a direct plane rejects a non-identity source geometry before programming");
	cleanup_r = dpu_scanout_release(&fixture->dpu.pipes[0]);
	check(!cleanup_r, "geometry negative test releases its scanout state");
	review_bo_destroy(fixture, &buffer);
	return cleanup_r;
}

static int retire_lifetime_test(struct review_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	struct review_bo first, second;
	display_layer_view first_layer, second_layer;
	int r, cleanup_r;

	r = review_bo_create(fixture, &first);
	if (r)
		return r;
	r = review_bo_create(fixture, &second);
	if (r) {
		review_bo_destroy(fixture, &first);
		return r;
	}
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &review_mode);
	first_layer = review_layer(&first);
	second_layer = review_layer(&second);
	if (!r)
		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &review_mode,
					  &first_layer, 1);
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	log_info("qcom-dpu-zc-review: after-first active=%u pending=%u frame=%u staged=%u",
		 pipe->active_slot, pipe->pending_slot, pipe->frame_pending,
		 pipe->staged_slot);
	if (!r) {
		clear_flush(fixture);
		inject_vsync(fixture);
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	}
	if (!r)
		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &review_mode,
					  &second_layer, 1);
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	log_info("qcom-dpu-zc-review: after-second-submit active=%u pending=%u frame=%u staged=%u",
		 pipe->active_slot, pipe->pending_slot, pipe->frame_pending,
		 pipe->staged_slot);
	if (!r) {
		clear_flush(fixture);
		inject_vsync(fixture);
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	}
	log_info("qcom-dpu-zc-review: retire slot0=%p slot1=%p first=%p second=%p first-map=%p active=%u result=%d",
		 pipe->scanout[0].buffers[0].cpu, pipe->scanout[1].buffers[0].cpu,
		 first.bo->cpu, second.bo->cpu, first.bo->dma_mapping,
		 pipe->active_slot, r);
	check(!r && first.bo->dma_mapping &&
		  pipe->scanout[0].buffers[0].cpu != first.bo->cpu &&
		  pipe->scanout[1].buffers[0].cpu != first.bo->cpu,
	      "retired direct slot detaches while its DMA mapping remains owned");
	if (!r) {
		bool first_mapping = first.bo->dma_mapping;

		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &review_mode, NULL, 0);
		if (!r)
			r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
		log_info("qcom-dpu-zc-review: blank-submit active=%u pending=%u frame=%u "
			 "first-map=%p second-map=%p result=%d",
			 pipe->active_slot, pipe->pending_slot, pipe->frame_pending,
			 first.bo->dma_mapping, second.bo->dma_mapping, r);
		if (!r) {
			clear_flush(fixture);
			inject_vsync(fixture);
			r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
		}
		log_info("qcom-dpu-zc-review: blank-retire active=%u pending=%u frame=%u "
			 "first-map=%p second-map=%p result=%d",
			 pipe->active_slot, pipe->pending_slot, pipe->frame_pending,
			 first.bo->dma_mapping, second.bo->dma_mapping, r);
		check(first_mapping && !r && pipe->active_slot == 0 &&
			  !pipe->pending_slot && !pipe->frame_pending &&
			  !first.bo->dma_mapping && second.bo->dma_mapping,
		      "blank retirement releases only the safe deferred direct mapping");
	}
	pipe->mode_on = false;
	pipe->frame_pending = false;
	cleanup_r = dpu_scanout_release(pipe);
	check(!cleanup_r, "direct lifetime test releases deferred and active slots");
	review_bo_destroy(fixture, &first);
	review_bo_destroy(fixture, &second);
	return r ?: cleanup_r;
}

static int wait_releases_deferred_test(struct review_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	struct review_bo first, second;
	display_layer_view first_layer, second_layer;
	int r, write_r, cleanup_r;

	r = review_bo_create(fixture, &first);
	if (r)
		return r;
	r = review_bo_create(fixture, &second);
	if (r) {
		review_bo_destroy(fixture, &first);
		return r;
	}
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &review_mode);
	first_layer = review_layer(&first);
	second_layer = review_layer(&second);
	if (!r)
		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &review_mode,
					  &first_layer, 1);
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	if (!r) {
		clear_flush(fixture);
		inject_vsync(fixture);
		r = dpu_crtc_ops.atomic_wait(&pipe->crtc);
	}
	if (!r)
		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &review_mode,
					  &second_layer, 1);
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	if (!r) {
		clear_flush(fixture);
		inject_vsync(fixture);
		r = dpu_crtc_ops.atomic_wait(&pipe->crtc);
	}
	write_r = gfx_bo_scanout_write_check(first.bo);
	log_info("qcom-dpu-zc-review: wait-retire r=%d first-map=%p write_r=%d",
		 r, first.bo->dma_mapping, write_r);
	check(!r && !first.bo->dma_mapping && write_r == 0,
	      "atomic_wait releases deferred direct scanout BO before producer reuse");
	pipe->mode_on = false;
	pipe->frame_pending = false;
	cleanup_r = dpu_scanout_release(pipe);
	check(!cleanup_r, "wait-retire test releases active direct slot");
	review_bo_destroy(fixture, &first);
	review_bo_destroy(fixture, &second);
	return r ?: cleanup_r;
}

static int qcom_dpu_zc_review_selftest(void)
{
	struct review_fixture *fixture = zalloc(sizeof(*fixture));
	int r;

	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(fixture);
	if (!r)
		r = writable_map_test(fixture);
	if (!r)
		r = geometry_gate_test(fixture);
	if (!r)
		r = retire_lifetime_test(fixture);
	if (!r)
		r = wait_releases_deferred_test(fixture);
	fixture_cleanup(fixture);
	free(fixture);
	log_info("DPU zero-copy review self test done: %u passed, %u failed",
		 passed, failed);
	return r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_zc_review, "qcom-dpu-zc-review",
			 "DPU zero-copy review behavior", qcom_dpu_zc_review_selftest,
			 SELFTEST_DEFAULT);
