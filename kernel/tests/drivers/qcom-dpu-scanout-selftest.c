// SPDX-License-Identifier: LGPL-3.0-or-later
/* Real coherent allocations with RAM latch/IRQ events from a kernel task. */
#define TAG "qcom-dpu-scanout-test"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include <kernel/tests/selftest.h>
#include <kernel/mm/cache.h>
#include <kernel/mm/pinned.h>
#include <kernel/interaction/display/display-handoff.h>
#include <stdio.h>
#include <stdlib.h>

struct scanout_fixture {
	qcom_dpu dpu;
	device dev;
	uint8_t *registers;
	task *worker;
	bool stop_worker;
	bool observed_owned;
	unsigned int injected;
	dma_addr_t alias;
	size_t alias_size;
};

static struct scanout_fixture *retained;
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

static int scanout_probe_dma(device *dev, size_t size, bool *covered)
{
	dma_addr_t dma = UINT64_MAX;
	uint64_t mask = dev->coherent_dma_mask ?: UINT64_MAX;
	void *cpu;

	if (covered)
		*covered = false;
	errno = 0;
	cpu = dma_alloc_noncontiguous(dev, size, &dma);
	if (!cpu)
		return errno ?: ENOMEM;
	if (covered)
		*covered = dma <= mask && size - 1 <= mask - dma;
	dma_free_coherent(dev, size, cpu, dma);
	return 0;
}

static void poison_source_regions(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;

	for (unsigned int i = 0; i < 2; i++) {
		uint32_t sspp = dpu->variant->sspp[i];

		for (unsigned int component = 0; component < 3; component++)
			for (unsigned int offset = 0; offset < 16; offset += 4)
				dpu_block_write(dpu, sspp, 0x100 + component * 0x10 + offset,
						UINT32_C(0x5a5aa5a5));
		dpu_block_write(dpu, sspp, 0x170, 7);
		dpu_block_write(dpu, sspp, 0x130, UINT32_C(0x5a5aa5a5));
		dpu_block_write(dpu, sspp, 0x134, 0xf);
		dpu_block_write(dpu, sspp, 0x138, UINT32_C(0x5a5aa5a5));
	}
}

static bool source_region_matches(qcom_dpu *dpu, unsigned int index,
				  uint32_t width, uint32_t height)
{
	uint32_t sspp = dpu->variant->sspp[index];

	for (unsigned int component = 0; component < 3; component++) {
		uint32_t base = sspp + 0x100 + component * 0x10;

		if (dpu_read(dpu, base) || dpu_read(dpu, base + 4) ||
		    dpu_read(dpu, base + 8) != (height << 16 | width))
			return false;
	}
	return true;
}

static bool solo_mode_matches(qcom_dpu *dpu, unsigned int index)
{
	uint32_t sspp = dpu->variant->sspp[index];

	if (dpu_read(dpu, sspp + 0x170) ||
	    dpu_read(dpu, sspp + 0x38) != BIT(31))
		return false;
	for (unsigned int component = 0; component < 3; component++)
		if (dpu_read(dpu, sspp + 0x10c + component * 0x10) != UINT32_C(0x5a5aa5a5))
			return false;
	return true;
}

static bool cdp_matches(qcom_dpu *dpu, unsigned int index, uint32_t expected)
{
	uint32_t sspp = dpu->variant->sspp[index];

	return dpu_read(dpu, sspp + 0x134) == expected &&
		dpu_read(dpu, sspp + 0x130) == UINT32_C(0x5a5aa5a5) &&
		dpu_read(dpu, sspp + 0x138) == UINT32_C(0x5a5aa5a5);
}

static void clear_flush(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];

	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_FLUSH, 0);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_START, 0);
	if (pipe->split_peer) {
		dpu_block_write(dpu, dpu->variant->ctl[1], CTL_FLUSH, 0);
		dpu_block_write(dpu, dpu->variant->ctl[1], CTL_START, 0);
	}
}

static void inject_irq(struct scanout_fixture *fixture, bool read_pointer)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	uint32_t mask = pipe->video_mode ? BIT(dpu_vsync_bit(pipe->intf_id))
			: read_pointer	 ? BIT(12)
					 : BIT(8);

	if (pipe->split_peer && !pipe->single_intf_split)
		mask |= BIT(dpu_vsync_bit(pipe->split_peer->intf_id));
	dpu_write(dpu, DPU_TOP_INTR_STATUS, mask);
	(void)dpu_irq_handler(0, dpu);
	/* RAM does not implement the interrupt controller's W1C side effect. */
	dpu_write(dpu, DPU_TOP_INTR_STATUS, 0);
}

static int latch_worker(void *arg)
{
	struct scanout_fixture *fixture = arg;
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];

	selftest_wait_while_state(!__atomic_load_n(&fixture->stop_worker, __ATOMIC_ACQUIRE),
		"stop_worker=0 frame_pending=%u", (unsigned)pipe->frame_pending) {
		if (pipe->frame_pending) {
			for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++) {
				struct qcom_dpu_buffer *slot = &pipe->scanout[i].buffers[0];

				if (slot->cpu && dma_is_coherent_allocation(&fixture->dev,
									    slot->dma, slot->size))
					fixture->observed_owned = true;
			}
			clear_flush(fixture);
			fixture->injected++;
			inject_irq(fixture, false);
		}
		task_msleep(1);
	}
	return 0;
}

static int start_worker(struct scanout_fixture *fixture)
{
	int r;

	fixture->stop_worker = false;
	fixture->observed_owned = false;
	fixture->injected = 0;
	fixture->worker = task_create_kernel_ex("dpu-ram-latch", latch_worker, fixture,
						TASK_PRIORITY_DEFAULT, false);
	if (!fixture->worker)
		return ENOMEM;
	r = task_start(fixture->worker);
	if (r) {
		task_free(fixture->worker);
		fixture->worker = NULL;
	}
	return r;
}

static int join_worker(struct scanout_fixture *fixture)
{
	int result, r;

	__atomic_store_n(&fixture->stop_worker, true, __ATOMIC_RELEASE);
	r = task_join(fixture->worker, &result);
	if (!r)
		fixture->worker = NULL;
	return r ? r : result;
}

static int stage_pattern(struct scanout_fixture *fixture, uint8_t pattern, color_format format,
			 size_t stride)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	size_t size = stride * 3;
	void *source = malloc(size);
	display_layer_view layer = {
		.info = {
			.state = { .visible = true, .opaque = true, .opacity = 255, .x = 1 },
			.width = 5, .height = 3, .stride = stride, .buffer_size = size,
			.format = format,
		},
		.buffer = source,
	};
	int r;

	if (!source)
		return ENOMEM;
	memset(source, pattern, size);
	r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, &layer, 1);
	memset(source, 0x9c, size);
	free(source);
	return r;
}

struct copy_model {
	qcom_dpu_pipe *pipe;
	completion entered, release;
	bool delay, fail, fenced;
	unsigned int batches;
};

static int copy_map(gfx2d_engine *engine, gfx_bo *bo, bool write, void **mapping)
{
	(void)engine;
	if (!bo->backing_valid || !bo->pages || (write && !bo->dma))
		return EFAULT;
	*mapping = bo->cpu;
	return 0;
}

static void copy_unmap(gfx2d_engine *engine, gfx_bo *bo, bool write, void *mapping)
{
	(void)engine, (void)bo, (void)write, (void)mapping;
}

static int copy_batch(gfx2d_engine *engine, const gfx2d_binding *ops, size_t count)
{
	struct copy_model *model = engine->private_data;

	model->batches++;
	model->fenced = !model->pipe->staged_valid && !model->pipe->frame_pending;
	if (model->delay) {
		complete(&model->entered);
		(void)wait_for_completion(&model->release);
	}
	if (model->fail) {
		memset(ops[0].dst, 0x69, 4);
		return EIO;
	}
	for (size_t i = 0; i < count; i++) {
		int r = gfx2d_cpu_exec(ops[i].op);

		if (r)
			return r;
	}
	return 0;
}

static const gfx2d_ops copy_ops = {
	.map = copy_map, .unmap = copy_unmap, .batch = copy_batch,
};

struct copy_job {
	qcom_dpu_pipe *pipe;
	display_layer_view layer;
	dpu_plane_plan plan;
};

static int copy_worker(void *argument)
{
	struct copy_job *job = argument;

	return dpu_scanout_stage_layers(job->pipe, &job->layer, 1, &job->plan);
}

static int gpu_copy_test(struct scanout_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	struct copy_model model = { .pipe = pipe, .delay = true };
	gfx2d_engine engine = { .name = "scanout-copy-model", .ops = &copy_ops,
		.caps = GFX2D_CAP(GFX2D_COPY) | GFX2D_CAP(GFX2D_BLEND),
		.formats = GFX2D_FORMAT(FORMAT_RGBA8888), .private_data = &model };
	struct copy_job job = { .pipe = pipe, .plan = { .layers = 1, .sizes = { 72 } },
		.layer = { .info = { .width = 5, .height = 3, .stride = 24, .buffer_size = 72,
			.format = FORMAT_RGBA8888,
			.state = { .opaque = true, .corner_radius = 1 } } } };
	gfx_bo *source = NULL;
	task *worker = NULL;
	bool registered = false;
	int result = 0, r = gfx_bo_create(5, 3, 24, FORMAT_RGBA8888, &source);

	if (r)
		return r;
	memset(source->cpu, 0x27, source->size);
	job.layer.bo = source;
	job.layer.buffer = source->cpu;
	completion_init(&model.entered, "copy-entered");
	completion_init(&model.release, "copy-release");
	r = gfx2d_engine_register(&engine);
	if (r)
		goto out;
	registered = true;
	worker = task_create_kernel_ex("dpu-copy", copy_worker, &job, TASK_PRIORITY_DEFAULT, false);
	if (!worker) { r = ENOMEM; goto out; }
	r = task_start(worker);
	if (r) { task_free(worker); worker = NULL; goto out; }
	r = selftest_wait_completion(&model.entered);
	check(!r && !pipe->staged_valid && model.fenced,
	      "scanout is not publishable while its GPU copy fence is delayed");
	complete_all(&model.release);
	if (task_join(worker, &result) && !r)
		r = EIO;
	worker = NULL;
	if (r || result) { r = r ? r : result; goto out; }
	uint8_t *first = pipe->scanout[pipe->staged_slot - 1].buffers[0].cpu;
	check(first[0] == 0x27 && first[3] == 255 && first[24 + 3] == 255 &&
	      first[48 + 3] == 0x27 && first[20] == 0,
	      "GPU staging preserves RGB, bottom alpha and initialized stride padding");
	pipe->active_slot = pipe->staged_slot;
	model.delay = false;
	r = copy_worker(&job);
	check(!r && pipe->staged_slot != pipe->active_slot && first[0] == 0x27,
	      "GPU staging keeps the active slot immutable");
	pipe->frame_pending = true;
	unsigned int before = model.batches;
	check(copy_worker(&job) == EBUSY && model.batches == before,
	      "pending DPU completion blocks slot reuse before another GPU submission");
	pipe->frame_pending = false;
	uint8_t *inactive = pipe->scanout[pipe->staged_slot - 1].buffers[0].cpu;
	memset(inactive, 0x51, 72);
	model.fail = true;
	check(copy_worker(&job) == EIO && !pipe->staged_valid && inactive[0] == 0x69 &&
	      inactive[4] == 0x51 && first[0] == 0x27,
	      "partial GPU failure never CPU-falls back or publishes a private slot");
	model.fail = false;
	check(!copy_worker(&job) && pipe->staged_valid,
	      "a completed GPU retry can replace the failed inactive contents");
	gfx_bo_put(source);
	source = NULL;
	r = gfx_bo_create_private(5, 3, 24, FORMAT_RGBA8888, &source);
	if (r)
		goto out;
	memset(source->cpu, 0x37, source->size);
	job.layer.bo = source;
	job.layer.buffer = source->cpu;
	before = model.batches;
	check(!copy_worker(&job) && model.batches == before && inactive[0] == 0x37,
	      "cached CPU-owned sources keep the software staging path");
	cache_wb_inv_data(source->cpu, source->size);
	source->gpu_dirty = true;
	check(!copy_worker(&job) && model.batches == before + 1,
	      "cached GPU-owned sources use a fenced staging batch");
	source->cpu_error = EIO;
	source->gpu_dirty = false;
	check(copy_worker(&job) == EIO && !pipe->staged_valid,
	      "unsafe DMA retirement forbids the cached staging fallback");
out:
	complete_all(&model.release);
	if (worker)
		(void)task_join(worker, NULL);
	if (registered)
		gfx2d_engine_unregister(&engine);
	pipe->active_slot = 0;
	gfx_bo_put(source);
	int cleanup = dpu_scanout_release(pipe);

	return r ? r : cleanup;
}

static int cdp_capability_tests(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	const qcom_dpu_variant *catalog = dpu->variant;
	qcom_dpu_variant variant = *catalog;
	int r;

	variant.cdp_sspp_mask = 0;
	dpu->variant = &variant;
	poison_source_regions(fixture);
	r = stage_pattern(fixture, 0x11, FORMAT_BGRA8888, 24);
	check(!r && cdp_matches(dpu, 0, 0xf) && cdp_matches(dpu, 1, 0xf),
	      "a catalog without CDP capability leaves the existing fetch-control registers untouched");
	if (r)
		goto out;
	variant = *catalog;
	variant.sspp[0] = catalog->sspp[4];
	variant.sspp_id[0] = DPU_SSPP_VIG0;
	poison_source_regions(fixture);
	r = stage_pattern(fixture, 0x11, FORMAT_BGRA8888, 24);
	check(!r && cdp_matches(dpu, 0, 0xf) && cdp_matches(dpu, 1, 9),
	      "DMA-only CDP match data excludes VIG while configuring the supported DMA peer");
out:
	dpu->variant = catalog;
	return r;
}

static int coverage_test(struct scanout_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	uint8_t pixels[32] = { 10, 20, 30, 128, 40, 50, 60, 255 };
	display_layer_view layer = {
		.buffer = pixels,
		.info = { .width = 2, .height = 2, .stride = 16, .buffer_size = sizeof(pixels),
			.format = FORMAT_BGRA8888, .state = { .visible = true, .opacity = 127 } },
	};
	dpu_plane_plan plan;
	int r = dpu_planes_check(pipe, &mode, &layer, 1, &plan, false);

	if (!r)
		r = dpu_scanout_stage_layers(pipe, &layer, 1, &plan);
	if (r)
		return r;
	uint8_t *copy = pipe->scanout[pipe->staged_slot - 1].buffers[0].cpu;

	check(copy[0] == 10 && copy[3] == 128 && copy[7] == 255 && copy[19] == 0 &&
		      pixels[3] == 128 && pixels[7] == 255,
	      "coverage staging preserves straight RGB and alpha for mixer modulation");
	layer.info.state.opaque = true;
	layer.info.state.corner_radius = 1;
	r = dpu_scanout_stage_layers(pipe, &layer, 1, &plan);
	check(!r && copy[3] == 255 && copy[19] == 0,
	      "rounded opaque layers ignore body alpha and retain corner-strip coverage");
	return r ? r : dpu_scanout_release(pipe);
}

static int geometry_fallback_test(void)
{
	uint8_t source[4 * 4 * 4], output[8 * 8 * 4];
	display_layer_view layer = { 0 };
	screen screen;
	area full = { { 0, 0 }, { 8, 8 } };
	display_layer_geometry geometry = {
		.source_x = 1, .source_y = 1, .source_width = 2,
		.source_height = 2, .destination_width = 2,
		.destination_height = 2,
	};
	int r;

	for (unsigned int y = 0; y < 4; y++)
		for (unsigned int x = 0; x < 4; x++) {
			uint8_t *pixel = source + (y * 4 + x) * 4;

			pixel[0] = (uint8_t)x;
			pixel[1] = (uint8_t)y;
			pixel[2] = 0xa5;
			pixel[3] = 0xff;
		}
	memzero(output, sizeof(output));
	r = screen_init(&screen, output, sizeof(output), 8, 8, 8 * 4,
			FORMAT_BGRA8888);
	if (r)
		return r;
	layer = (display_layer_view) {
		.buffer = source,
		.info = {
			.width = 4, .height = 4, .stride = 4 * 4,
			.buffer_size = sizeof(source), .format = FORMAT_BGRA8888,
			.geometry = geometry,
			.state = {
				.visible = true, .opaque = true, .opacity = 255,
				.x = 2, .y = 1, .geometry = geometry,
			},
		},
	};
	r = display_software_compose(&screen, &layer, 1, &full);
	check(!r && !memcmp(output + (1 * 8 + 2) * 4,
			source + (1 * 4 + 1) * 4, 4) &&
			!memcmp(output + (2 * 8 + 3) * 4,
			source + (2 * 4 + 2) * 4, 4) &&
			output[0] == 0 && output[1] == 0 && output[2] == 0 && output[3] == 255,
		"software fallback and capture honor a cropped source rectangle");
	{
		display_layer_info info = layer.info;

		check(!display_layer_geometry_is_identity(&info),
			"a cropped geometry is rejected by the direct-view identity gate");
		info.geometry = (display_layer_geometry) { 0 };
		info.state.geometry = (display_layer_geometry) { 0 };
		check(display_layer_geometry_is_identity(&info),
			"an empty geometry normalizes to an identity direct view");
	}
	return r;
}

static int direct_binding_test(struct scanout_fixture *fixture)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[0];
	const size_t size = 2U * 2U * 4U;
	dma_addr_t dma = UINT64_MAX;
	gfx_bo *source = NULL, *unmapped = NULL;
	display_layer_view layers[2];
	dpu_plane_plan plan;
	void *cpu;
	int r, cleanup;

	cpu = dma_alloc_noncontiguous(&fixture->dev, size, &dma);
	if (!cpu)
		return errno ?: ENOMEM;
	r = gfx_bo_import_dma(&fixture->dev, cpu, dma, size, 2, 2, 8,
				      FORMAT_BGRA8888, &source);
	if (r)
		goto free_dma;
	memset(cpu, 0x42, size);
	for (unsigned int i = 0; i < ARRAY_SIZE(layers); i++)
		layers[i] = (display_layer_view) {
			.buffer = source->cpu,
			.bo = source,
			.info = {
				.width = 2, .height = 2, .stride = 8,
				.buffer_size = size, .format = FORMAT_BGRA8888,
				.state = { .visible = true, .opaque = true, .opacity = 255,
					.x = (int64_t)i * 2 },
			},
		};
	{
		static uint8_t pattern[2U * 2U * 4U];
		display_layer_view staged = layers[0];
		int staged_r;

		memset(pattern, 0x17, sizeof(pattern));
		staged.bo = NULL;
		staged.buffer = pattern;
		r = dpu_planes_commit(pipe, &mode, layers, 1);
		staged_r = r ? r : dpu_planes_commit(pipe, &mode, &staged, 1);
		check(!staged_r && !pipe->staged_direct && *(const uint8_t *)source->cpu == 0x42 &&
				pipe->scanout[pipe->staged_slot - 1].buffers[0].cpu != source->cpu,
				"a frame staged over a direct one leaves the client's BO alone");
		pipe->source_mask = pipe->source_retired = pipe->source_flush = 0;
		(void)dpu_scanout_release(pipe);
	}
	r = dpu_planes_commit(pipe, &mode, layers, ARRAY_SIZE(layers));
	check(!r && pipe->staged_direct && pipe->staged_valid && pipe->staged_slot &&
			pipe->scanout[pipe->staged_slot - 1].buffers[0].bo == source &&
			pipe->scanout[pipe->staged_slot - 1].buffers[0].cpu == source->cpu &&
			dpu_read(&fixture->dpu, fixture->dpu.variant->sspp[0] + SSPP_SRC0_ADDR) == dma,
			"DPU planes retain and program the layer BO DMA address directly");
	check(source->refs >= 3, "duplicate layer BO references survive a pending direct frame");
	check(gfx_bo_scanout_acquire(source, &fixture->dev) == EBUSY &&
		gfx_bo_scanout_release(source, &fixture->dev) == EACCES,
		"a second owner cannot mutate or release an active scanout BO");
	check(gfx_bo_cpu_acquire(source) == EBUSY,
		"a BO retained by direct scanout cannot be returned to a CPU writer");
	{
		gfx2d_engine map_engine = { .name = "scanout-write-map", .ops = &copy_ops };
		void *mapping = NULL;

		check(gfx2d_map_bo(&map_engine, source, true, &mapping) == EBUSY,
			"a non-owner writable gfx2d map is rejected during direct scanout");
	}
	if (r)
		goto release_source;
	check(pipe->scanout[pipe->staged_slot - 1].buffers[0].bo &&
			pipe->scanout[pipe->staged_slot - 1].buffers[0].direct,
			"the frame reference keeps a direct BO alive after the snapshot releases it");
	pipe->source_mask = pipe->source_retired = pipe->source_flush = 0;
	cleanup = dpu_scanout_release(pipe);
	check(!cleanup && !pipe->staged_direct && !dpu_scanout_present(pipe),
			"direct BO references are released after the frame slot retires");
	check(!cleanup && !gfx_bo_cpu_acquire(source),
		"the direct BO becomes CPU accessible after scanout retirement");
	source->gpu_dirty = true;
	check(dpu_scanout_needs_clean(source), "a BO the CPU may write at any time is cleaned for each frame");
	source->cpu_managed = true;
	check(!dpu_scanout_needs_clean(source), "one only the GPU wrote is shown without cache work");
	check(!gfx_bo_cpu_acquire(source) && dpu_scanout_needs_clean(source),
		"and is cleaned again once the CPU has taken it");
	gfx_bo_put(source);
	source = NULL;
	if (cleanup) {
		r = cleanup;
		goto free_dma;
	}
	layers[0].bo = NULL;

	/* A non-identity destination is rejected until the scaler phase exists. */
	layers[0].info.geometry = (display_layer_geometry) {
		.source_width = 1, .source_height = 2,
		.destination_width = 2, .destination_height = 2,
	};
	check(dpu_planes_check(pipe, &mode, layers, 1, &plan, false) == ENOTSUP &&
			!pipe->source_mask,
			"scaled geometry is rejected without programming a stale scaler");

	r = gfx_bo_create(2, 2, 8, FORMAT_BGRA8888, &unmapped);
	if (!r) {
		uint64_t mask = fixture->dev.coherent_dma_mask ?: UINT64_MAX;
		bool covered;
		int probe_r, commit_r;

		layers[0].info.geometry = (display_layer_geometry) { 0 };
		layers[0].buffer = unmapped->cpu;
		layers[0].bo = unmapped;
		probe_r = scanout_probe_dma(&fixture->dev, size, &covered);
		commit_r = dpu_planes_commit(pipe, &mode, layers, 1);
		log_info("qcom-dpu-scanout: mask=%#llx size=%zu probe=%d covered=%u path=staging result=%d",
			(unsigned long long)mask, size, probe_r, covered ? 1U : 0U, commit_r);
		check(!probe_r && covered && !commit_r && !pipe->staged_direct &&
			pipe->staged_valid,
			"a mask covering the buffer requires successful shmem staging");
		if (!commit_r)
			r = dpu_scanout_release(pipe);
		else
			r = commit_r;
	}
	gfx_bo_put(unmapped);
	unmapped = NULL;
	if (r)
		goto free_dma;
	r = dma_set_mask_and_coherent(&fixture->dev, PAGE_SIZE - 1);
	if (r)
		goto free_dma;
	r = gfx_bo_create(2, 2, 8, FORMAT_BGRA8888, &unmapped);
	if (!r) {
		uint64_t mask = fixture->dev.coherent_dma_mask ?: UINT64_MAX;
		bool covered;
		int probe_r, commit_r;

		layers[0].info.geometry = (display_layer_geometry) { 0 };
		layers[0].buffer = unmapped->cpu;
		layers[0].bo = unmapped;
		probe_r = scanout_probe_dma(&fixture->dev, size, &covered);
		commit_r = dpu_planes_commit(pipe, &mode, layers, 1);
		log_info("qcom-dpu-scanout: mask=%#llx size=%zu probe=%d covered=%u path=reject result=%d",
			(unsigned long long)mask, size, probe_r, covered ? 1U : 0U, commit_r);
		check(probe_r && !covered && commit_r == ENOTSUP &&
			!pipe->staged_direct && !pipe->staged_valid,
			"a mask unable to cover the buffer rejects staging with ENOTSUP");
		if (!commit_r)
			r = dpu_scanout_release(pipe);
		else
			r = commit_r == ENOTSUP ? 0 : commit_r;
	}
	gfx_bo_put(unmapped);
	unmapped = NULL;
	(void)dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	{
		int result = r == ENOTSUP ? 0 : r;

		dma_free_coherent(&fixture->dev, size, cpu, dma);
		return result;
	}
release_source:
	pipe->source_mask = pipe->source_retired = pipe->source_flush = 0;
	(void)dpu_scanout_release(pipe);
	gfx_bo_put(source);
free_dma:
	(void)dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	dma_free_coherent(&fixture->dev, size, cpu, dma);
	return r;
}

static int allocation_test(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	display_timing large = mode;
	dpu_plane_plan plan;
	uint32_t pixel = 0xff102030;
	display_layer_view layers[2];
	int r;

	large.hdisplay = 3200;
	large.htotal = 3360;
	large.vdisplay = 2136;
	large.vtotal = 2200;
	for (unsigned int i = 0; i < ARRAY_SIZE(layers); i++)
		layers[i] = (display_layer_view) {
			.buffer = &pixel,
			.info = { .width = 3200, .height = 2136, .stride = 12800,
				.buffer_size = 27340800, .format = FORMAT_BGRA8888,
				.state = { .visible = true, .opaque = true, .opacity = 255 } },
		};
	pipe->split_peer = &dpu->pipes[1];
	layers[1].info.state.opacity = 128;
	r = dpu_planes_check(pipe, &large, layers, 2, &plan, false);
	check(!r && plan.size == 54681600 && plan.count == 4 &&
		      plan.size > dma_max_coherent_size(&fixture->dev) && !pipe->source_mask,
	      "3200x2136 surfaces remain eligible when their sum exceeds the contiguous limit");
	r = dpu_planes_check(pipe, &large, layers, 1, &plan, false);
	check(!r && plan.size == 27340800 && plan.count == 2,
	      "a single full-resolution layer remains eligible for dual-mixer scanout");
	layers[0].info.height = 3200;
	layers[0].info.buffer_size = 40960000;
	r = dpu_planes_check(pipe, &large, layers, 1, &plan, false);
	check(r == ENOTSUP && !pipe->source_mask,
	      "a single oversized surface without an IOMMU still requests software fallback");
	pipe->split_peer = NULL;
	layers[0].info.width = layers[0].info.height = 1;
	layers[0].info.stride = layers[0].info.buffer_size = 4;
	r = dma_set_mask_and_coherent(&fixture->dev, PAGE_SIZE - 1);
	if (r)
		return r;
	r = dpu_planes_commit(pipe, &mode, layers, 1);
	check(r == ENOTSUP && !pipe->staged_valid && !pipe->scanout_cleanup_pending &&
		      !pipe->source_mask && !pipe->multi,
	      "failed plane DMA allocation requests software fallback before changing hardware");
	return dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
}

static int multi_test(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	uint32_t pixels[2][4] = { { 0xff102030, 0x80405060 }, { 0xff708090, 0x40a0b0c0 } };
	display_layer_view layers[2];
	qcom_dpu_handoff_saved saved;
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(layers); i++)
		layers[i] = (display_layer_view) {
			.buffer = pixels[i],
			.info = { .width = 2, .height = 2, .stride = 8, .buffer_size = sizeof(pixels[i]),
				.format = FORMAT_BGRA8888,
				.state = { .x = i * 3, .visible = true, .opacity = 255 } },
		};
	pipe->plane.max_layers = 6;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	if (r || (r = start_worker(fixture)))
		return r;
	r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, layers, ARRAY_SIZE(layers));
	check(!r && dpu_handoff_bind(pipe, 0x100000, 32, &saved) == EBUSY && pipe->multi,
	      "handoff rejects a staged multi-plane plan before it owns a latched frame");
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && pipe->multi && pipe->planes.count == 2,
	      "two alpha sources submit through the owned scanout frame lifecycle");
	if (r)
		return r;
	memset(pixels, 0x9c, sizeof(pixels));
	r = dpu_handoff_bind(pipe, 0x100000, 32, &saved);
	check(!r && saved.slot && pipe->handoff_bound &&
	      pipe->scanout[saved.slot - 1].buffers[0].cpu,
	      "handoff keeps the saved scanout slot owned while its temporary frame retires");
	check(!r && saved.multi && saved.slot && !pipe->multi && pipe->handoff_bound &&
		      ((uint32_t *)pipe->scanout[saved.slot - 1].buffers[0].cpu)[0] == 0xff102030,
	      "firmware handoff latches one plane while retaining the copied multi-plane payload");
	if (r)
		return r;
	r = dpu_handoff_unbind(pipe, &saved);
	check(!r && pipe->multi && !pipe->handoff_bound && pipe->planes.count == 2 &&
		      dpu_read(dpu, dpu->variant->lm[0] + LM_BLEND0_BASE_V12 + LM_BLEND0_STRIDE_V12 +
				    LM_BLEND_FG_SRC_SEL_V12) != LM_SRC_SEL_RESET_V12,
	      "handoff rollback restores every multi-plane selector and its retained DMA arena");
	if (r)
		return r;
	r = stage_pattern(fixture, 0x33, FORMAT_BGRA8888, 24);
	check(!r && !pipe->multi && pipe->source_retired &&
		      dpu_read(dpu, dpu->variant->lm[0] + LM_BLEND0_BASE_V12 + LM_BLEND0_STRIDE_V12 +
				    LM_BLEND_FG_SRC_SEL_V12) == LM_SRC_SEL_RESET_V12,
	      "return to a legacy plane clears old blend stages and holds retiring sources");
	if (!r)
		r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	int joined = join_worker(fixture);

	return r ? r : joined ? joined : dpu_scanout_release(pipe);
}

static int handoff_commit_test(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	device *dma_dev = dpu_dma_device(dpu);
	mm_pinned_region *memory = mm_pinned_alloc(0);
	void *prepared = NULL;
	int r, joined;

	check(memory != NULL, "allocate pinned framebuffer for DPU handoff commit test");
	if (!memory)
		return ENOMEM;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	if (r || (r = start_worker(fixture))) {
		mm_pinned_unref(memory);
		return r;
	}
	display_handoff_frame frame = {
		.memory = memory,
		.mode = {
			.width = mode.hdisplay,
			.height = mode.vdisplay,
			.stride = mode.hdisplay * 4U,
			.format = FORMAT_BGRA8888,
		},
	};
	__atomic_store_n(&dma_dev->dma_handoff_retained, false, __ATOMIC_RELEASE);
	r = dpu_crtc_handoff_ops.prepare(&pipe->crtc, &pipe->timing, &frame, &prepared);
	check(!r && prepared != NULL, "prepare DPU handoff for retained scanout");
	if (!r)
		r = dpu_crtc_handoff_ops.drain(&pipe->crtc, prepared);
	check(!r && pipe->handoff_bound &&
	      !__atomic_load_n(&dma_dev->dma_handoff_retained, __ATOMIC_ACQUIRE),
	      "drain binds retained scanout without prematurely setting dma_handoff_retained");
	if (!r)
		r = dpu_crtc_handoff_ops.commit(&pipe->crtc, prepared);
	check(!r && __atomic_load_n(&dma_dev->dma_handoff_retained, __ATOMIC_ACQUIRE),
	      "dpu_handoff_commit marks the DPU DMA device dma_handoff_retained");
	if (prepared) {
		(void)dpu_crtc_handoff_ops.rollback(&pipe->crtc, prepared);
		dpu_crtc_handoff_ops.release(&pipe->crtc, prepared);
	}
	__atomic_store_n(&dma_dev->dma_handoff_retained, false, __ATOMIC_RELEASE);
	if (!r)
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	joined = join_worker(fixture);
	mm_pinned_unref(memory);
	return r ? r : joined ? joined : dpu_scanout_release(pipe);
}

static int video_test(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0], *peer = &dpu->pipes[1];
	void *first, *second;
	dma_addr_t dma_first, dma_second;
	int r;

	pipe->split_peer = peer;
	peer->split_owner = pipe;
	peer->bound = peer->video_mode = true;
	peer->intf_id = 2;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && pipe->mode_on && peer->mode_on, "enable two native video interfaces");
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && !pipe->mode_on && !peer->mode_on,
	      "an initial mode without a submitted DMA stops without invented frame events");
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	if (r)
		return r;
	{
		struct dpu_irq first_underrun = dpu_underrun_irq(pipe);
		struct dpu_irq peer_underrun = dpu_underrun_irq(peer);
		uint64_t events = pipe->frame_events;

		check(first_underrun.bank == DPU_IRQ_TOP0 && first_underrun.bit == 26 &&
			      peer_underrun.bank == DPU_IRQ_TOP0 && peer_underrun.bit == 28 &&
			      (dpu_read(dpu, DPU_TOP_INTR_EN) & (BIT(26) | BIT(28))) ==
				      (BIT(26) | BIT(28)),
		      "video interfaces enable the underrun beside each vsync");
		dpu_write(dpu, DPU_TOP_INTR_STATUS, BIT(26) | BIT(28));
		(void)dpu_irq_handler(0, dpu);
		dpu_write(dpu, DPU_TOP_INTR_STATUS, 0);
		check(pipe->underruns == 1 && peer->underruns == 1 &&
			      pipe->frame_events == events,
		      "underruns are counted per interface and are not frame events");
	}
	r = cdp_capability_tests(fixture);
	if (r)
		return r;
	poison_source_regions(fixture);
	r = stage_pattern(fixture, 0x11, FORMAT_BGRA8888, 24);
	first = pipe->scanout[0].buffers[0].cpu;
	dma_first = pipe->scanout[0].buffers[0].dma;
	check(!r && first && pipe->staged_slot == 1 && !pipe->frame_pending && !pipe->active_slot &&
		  ((uint8_t *)first)[0] == 0x11 && ((uint8_t *)first)[71] == 0x11 &&
		  pipe->scanout[0].buffers[0].size == 72 &&
		  dma_is_coherent_allocation(&fixture->dev, dma_first, 72),
	      "copy validated stride rows into owned coherent storage before caller free");
	check(dpu_read(dpu, dpu->variant->sspp[0] + SSPP_SRC0_ADDR) == dma_first &&
		  dpu_read(dpu, dpu->variant->sspp[1] + SSPP_SRC0_ADDR) == dma_first &&
		  !dpu_read(dpu, dpu->variant->sspp[0] + SSPP_SRC_XY) &&
		  dpu_read(dpu, dpu->variant->sspp[1] + SSPP_SRC_XY) == 3 &&
		  dpu_read(dpu, dpu->variant->sspp[0] + SSPP_SRC_YSTRIDE0) == 24,
	      "preserve odd-width source stride and horizontal tile offsets on both SSPPs");
	check(!r && source_region_matches(dpu, 0, 3, 3) && source_region_matches(dpu, 1, 2, 3),
	      "override each RGB component with its clipped tile ROI and zero edge extension");
	check(!r && solo_mode_matches(dpu, 0) && solo_mode_matches(dpu, 1),
	      "clear stale multirect before enabling pixel override and preserve register gaps");
	check(!r && cdp_matches(dpu, 0, 9) && cdp_matches(dpu, 1, 9),
	      "linear RGB enables supported DMA prefetch and clears stale metadata and tile modes");
	inject_irq(fixture, false);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_START, 0);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_PREPARE, 0);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && dpu_read(dpu, dpu->variant->ctl[0] + CTL_FLUSH) &&
		  !dpu_read(dpu, dpu->variant->ctl[0] + CTL_START) &&
		  !dpu_read(dpu, dpu->variant->ctl[0] + CTL_PREPARE),
	      "video mode latches flushes at vsync without CTL_START or CTL_PREPARE");
	clear_flush(fixture);
	check(!r && stage_pattern(fixture, 0x22, FORMAT_BGRA8888, 24) == ETIMEDOUT &&
		  pipe->frame_pending && pipe->pending_slot == 1 &&
		  !pipe->scanout[1].buffers[0].cpu &&
		  pipe->scanout[0].buffers[0].cpu == first && ((uint8_t *)first)[0] == 0x11,
	      "a pre-submit vblank cannot retire a new DMA or permit payload reuse");
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_FLUSH, 1);
	dpu_block_write(dpu, dpu->variant->ctl[1], CTL_FLUSH, 1);
	inject_irq(fixture, false);
	r = stage_pattern(fixture, 0x22, FORMAT_BGRA8888, 24);
	check(r == ETIMEDOUT && pipe->frame_pending && !pipe->scanout[1].buffers[0].cpu &&
		  pipe->scanout[0].buffers[0].cpu == first,
	      "fresh vblank without CTL flush acknowledgment retains the pending allocation");
	clear_flush(fixture);
	r = stage_pattern(fixture, 0x22, FORMAT_BGRA8888, 24);
	second = pipe->scanout[1].buffers[0].cpu;
	dma_second = pipe->scanout[1].buffers[0].dma;
	check(!r && pipe->active_slot == 1 && pipe->staged_slot == 2 && second && first != second &&
		  dma_first != dma_second && ((uint8_t *)second)[0] == 0x22 &&
		  ((uint8_t *)first)[0] == 0x11,
	      "the next frame uses the inactive slot while the previous fetched copy stays owned");
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc) == EBUSY &&
		  pipe->scanout[0].buffers[0].cpu == first &&
		  pipe->scanout[1].buffers[0].cpu == second,
	      "plane retirement cannot free active or pending hardware scanout storage");
	clear_flush(fixture);
	inject_irq(fixture, false);
	poison_source_regions(fixture);
	r = stage_pattern(fixture, 0x33, FORMAT_RGB565, 12);
	check(!r && pipe->active_slot == 2 && pipe->staged_slot == 1 &&
		  pipe->scanout[0].buffers[0].cpu == first &&
		  pipe->scanout[1].buffers[0].cpu == second &&
		  ((uint8_t *)first)[0] == 0x33 && ((uint8_t *)second)[0] == 0x22 &&
		  dpu_read(dpu, dpu->variant->sspp[0] + SSPP_SRC0_ADDR) == dma_first &&
		  dpu_read(dpu, dpu->variant->sspp[1] + SSPP_SRC_YSTRIDE0) == 12,
	      "reuse the retired odd/even slot with a different native packed pixel format");
	check(!r && source_region_matches(dpu, 0, 3, 3) && source_region_matches(dpu, 1, 2, 3),
	      "a later packed format commit refreshes all component regions after stale state");
	check(!r && solo_mode_matches(dpu, 0) && solo_mode_matches(dpu, 1),
	      "every new single-rectangle commit disables stale multirect mode");
	check(!r && cdp_matches(dpu, 0, 9) && cdp_matches(dpu, 1, 9),
	      "each packed RGB commit restores linear prefetch without changing neighboring controls");
	fixture->alias_size = pipe->scanout[0].buffers[0].size;
	fixture->alias = dma_map_single(&fixture->dev, first, fixture->alias_size, DMA_TO_DEVICE);
	if (fixture->alias == UINT64_MAX)
		return errno ?: EIO;
	r = stage_pattern(fixture, 0x55, FORMAT_BGRA8888, 32);
	check(r == EBUSY && pipe->scanout[0].buffers[0].cpu == first &&
		  pipe->scanout[0].buffers[0].retiring &&
	      pipe->active_slot == 2 && ((uint8_t *)first)[0] == 0x33,
	      "a larger frame cannot replace an inactive slot whose coherent free is blocked");
	r = stage_pattern(fixture, 0x66, FORMAT_RGB565, 12);
	check(r == EBUSY && pipe->scanout[0].buffers[0].cpu == first && !pipe->staged_valid &&
	      ((uint8_t *)first)[0] == 0x33,
	      "a smaller fallback frame cannot reuse a slot whose mapping is closing");
	dma_unmap_single(&fixture->dev, fixture->alias, fixture->alias_size, DMA_TO_DEVICE);
	fixture->alias = UINT64_MAX;
	r = stage_pattern(fixture, 0x33, FORMAT_RGB565, 12);
	first = pipe->scanout[0].buffers[0].cpu;
	check(!r && first && !pipe->scanout[0].buffers[0].retiring && pipe->staged_slot == 1 &&
	      pipe->scanout[1].buffers[0].cpu == second,
	      "staging retries the exact closing allocation before admitting a new payload");
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->mode_on && peer->mode_on && pipe->stop_pending &&
		  pipe->frame_pending && pipe->scanout[0].buffers[0].cpu == first &&
		  pipe->scanout[1].buffers[0].cpu == second &&
		  dpu_read(dpu, dpu->variant->intf[1] + INTF_TIMING_ENGINE_EN) == 1,
	      "a route-off timeout retains timing, both coherent slots and retry state");
	clear_flush(fixture);
	inject_irq(fixture, false);
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->stop_pending && pipe->mode_on,
	      "one fresh video boundary is insufficient to prove the routed-off fetch is drained");
	r = start_worker(fixture);
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && !pipe->mode_on && !peer->mode_on && !pipe->frame_pending &&
		  !pipe->stop_pending && fixture->observed_owned && fixture->injected &&
		  !dpu_read(dpu, dpu->variant->intf[1] + INTF_TIMING_ENGINE_EN) &&
		  !dpu_read(dpu, dpu->variant->intf[2] + INTF_TIMING_ENGINE_EN),
	      "a scheduler-injected second fresh boundary completes the exact retained stop");
	if (join_worker(fixture))
		return EIO;
	fixture->alias_size = pipe->scanout[1].buffers[0].size;
	fixture->alias = dma_map_single(&fixture->dev, second, fixture->alias_size, DMA_TO_DEVICE);
	if (fixture->alias == UINT64_MAX)
		return errno ?: EIO;
	r = dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc);
	check(r == EBUSY && !pipe->scanout[0].buffers[0].cpu &&
		  pipe->scanout[1].buffers[0].cpu == second &&
		  pipe->scanout[1].buffers[0].dma == dma_second &&
		  pipe->scanout[1].buffers[0].size == fixture->alias_size,
	      "a real DMA alias blocks free and retains only the exact unfinished allocation");
	dma_unmap_single(&fixture->dev, fixture->alias, fixture->alias_size, DMA_TO_DEVICE);
	fixture->alias = UINT64_MAX;
	r = dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc);
	check(!r && !pipe->scanout[0].buffers[0].cpu && !pipe->scanout[1].buffers[0].cpu &&
		  !pipe->active_slot &&
		  pipe->active_dma == UINT64_MAX &&
		  !dma_is_coherent_allocation(&fixture->dev, dma_second, 72),
	      "plane cleanup retries the remaining owner after checked CRTC stop succeeds");
	return r;
}

static int command_test(struct scanout_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0], *unsupported = &dpu->pipes[4];
	int r;

	unsupported->bound = true;
	unsupported->video_mode = false;
	r = dpu_crtc_ops.atomic_enable(&unsupported->crtc, &mode);
	check(r == ENOTSUP && !unsupported->mode_on,
	      "a command pipe without a supported done interrupt cannot report success");
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	if (r)
		return r;
	r = stage_pattern(fixture, 0x44, FORMAT_BGRA8888, 24);
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	if (r)
		return r;
	clear_flush(fixture);
	inject_irq(fixture, true);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->frame_pending && pipe->scanout[0].buffers[0].cpu,
	      "read-pointer vblank cannot substitute for command DMA pingpong completion");
	inject_irq(fixture, false);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && !pipe->frame_pending && pipe->active_slot == 1,
	      "legacy command PP done and cleared START/FLUSH retire the submitted frame");
	r = start_worker(fixture);
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && !pipe->mode_on && !pipe->frame_pending && fixture->observed_owned &&
		  fixture->injected && !dpu_read(dpu, dpu->variant->pingpong[0] + PP_TEAR_CHECK_EN),
	      "checked command stop waits for real task-injected PP done before TE teardown");
	if (join_worker(fixture))
		return EIO;
	r = dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc);
	check(!r && !pipe->scanout[0].buffers[0].cpu && !pipe->scanout[1].buffers[0].cpu,
	      "command scanout ownership retires only after the checked stop");
	return r;
}

static int run_case(bool video)
{
	struct scanout_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dpu *dpu;
	int r, cleanup;

	if (!fixture)
		return ENOMEM;
	fixture->alias = UINT64_MAX;
	dpu = &fixture->dpu;
	dpu->dev = &fixture->dev;
	dpu->variant = video ? &dpu_v12_0_sm8750 : &dpu_v4_0_sdm845;
	dpu->vsync_rate = 19200000;
	fixture->registers = zalloc(dpu->variant->maximum_offset + 4);
	if (!fixture->registers) {
		free(fixture);
		return ENOMEM;
	}
	dpu->base = fixture->registers;
	spinlock_init(&dpu->irq_lock);
	snprintf(fixture->dev.id, sizeof(fixture->dev.id), "dpu-owned-%u", video);
	r = dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	if (r)
		goto out;
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		pipe->dpu = dpu;
		pipe->plane.private = pipe;
		pipe->crtc.private = pipe;
		pipe->active_dma = UINT64_MAX;
		spinlock_init(&pipe->frame_lock);
		completion_init(&pipe->frame_done, "dpu-owned-frame");
	}
	dpu->pipes[0].bound = true;
	dpu->pipes[0].video_mode = video;
	dpu->pipes[0].intf_id = video ? 1 : 2;
	if (video) {
		r = gpu_copy_test(fixture);
		if (r)
			goto out;
		r = allocation_test(fixture);
		if (r)
			goto out;
	}
	if (video && (r = coverage_test(fixture)))
		goto out;
	if (video && (r = geometry_fallback_test()))
		goto out;
	if (video && (r = direct_binding_test(fixture)))
		goto out;
	if (video && (r = multi_test(fixture)))
		goto out;
	if (video && (r = handoff_commit_test(fixture)))
		goto out;
	r = video ? video_test(fixture) : command_test(fixture);
out:
	if (fixture->worker) {
		cleanup = join_worker(fixture);
		if (cleanup)
			goto keep;
	}
	if (fixture->alias != UINT64_MAX) {
		dma_unmap_single(&fixture->dev, fixture->alias, fixture->alias_size, DMA_TO_DEVICE);
		fixture->alias = UINT64_MAX;
	}
	if (dpu->pipes[0].mode_on) {
		cleanup = start_worker(fixture);
		if (cleanup)
			goto keep;
		cleanup = dpu_crtc_ops.atomic_disable_checked(&dpu->pipes[0].crtc);
		if (join_worker(fixture) && !cleanup)
			cleanup = EIO;
		if (cleanup)
			goto keep;
	}
	cleanup = dpu_scanout_release(&dpu->pipes[0]);
	if (cleanup)
		goto keep;
	free(fixture->registers);
	free(fixture);
	return r;
keep:
	retained = fixture;
	return cleanup;
}

static int qcom_dpu_scanout_selftest(void)
{
	int r;

	if (retained)
		return EBUSY;
	passed = failed = 0;
	r = run_case(true);
	if (!r)
		r = run_case(false);
	log_info("Qualcomm DPU scanout self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_scanout, "qcom-dpu-scanout", "Qualcomm owned scanout retirement",
			 qcom_dpu_scanout_selftest, SELFTEST_DEFAULT);
