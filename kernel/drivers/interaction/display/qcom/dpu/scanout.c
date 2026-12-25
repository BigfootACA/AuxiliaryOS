// SPDX-License-Identifier: LGPL-3.0-or-later
/* Imported layer storage may change as soon as its commit returns. */
#include "internal.h"
#include <kernel/task/task.h>

static void dpu_copy_surface(void *dest, const void *source, size_t size)
{
	for (size_t offset = 0; offset < size;) {
		size_t chunk = MIN(size - offset, (size_t)65536);

		memcpy((uint8_t *)dest + offset, (const uint8_t *)source + offset, chunk);
		offset += chunk;
		task_yield_if_safe();
	}
}

bool dpu_scanout_present(const qcom_dpu_pipe *pipe)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++)
		for (unsigned int j = 0; j < DPU_MAX_SOURCES; j++)
			if (pipe->scanout[i].buffers[j].cpu)
				return true;
	return false;
}

static int dpu_buffer_release(device *dev, struct qcom_dpu_buffer *buffer)
{
	int r;

	if (!buffer->cpu)
		return 0;
	buffer->retiring = true;
	if (buffer->direct) {
		r = gfx_bo_scanout_release(buffer->bo, buffer->scanout_owner);
		if (r)
			return r;
		gfx_bo_dma_unmap(buffer->bo, dev);
		gfx_bo_put(buffer->bo);
		*buffer = (struct qcom_dpu_buffer) { 0 };
		return 0;
	}
	gfx_bo_put(buffer->bo);
	buffer->bo = NULL;
	r = dma_free_coherent_checked(dev, buffer->size, buffer->cpu, buffer->dma);
	if (!r)
		*buffer = (struct qcom_dpu_buffer) { 0 };
	return r;
}

int dpu_scanout_defer_slot(qcom_dpu_pipe *pipe, unsigned int slot)
{
	if (!pipe || slot < 1 || slot > ARRAY_SIZE(pipe->scanout))
		return EINVAL;
	if (pipe->deferred_scanout_valid)
		return EBUSY;
	pipe->deferred_scanout = pipe->scanout[slot - 1];
	pipe->scanout[slot - 1] = (struct qcom_dpu_scanout) { 0 };
	pipe->deferred_scanout_valid = true;
	return 0;
}

int dpu_scanout_release_deferred(qcom_dpu_pipe *pipe)
{
	device *dev;
	int first = 0, r;

	if (!pipe || !pipe->dpu)
		return EINVAL;
	if (!pipe->deferred_scanout_valid)
		return 0;
	dev = dpu_dma_device(pipe->dpu);
	for (unsigned int i = 0; i < DPU_MAX_SOURCES; i++) {
		r = dpu_buffer_release(dev, &pipe->deferred_scanout.buffers[i]);
		if (r && !first)
			first = r;
	}
	if (first)
		return first;
	pipe->deferred_scanout = (struct qcom_dpu_scanout) { 0 };
	pipe->deferred_scanout_valid = false;
	return 0;
}

static int dpu_scanout_begin(qcom_dpu_pipe *pipe, const size_t *sizes,
				     size_t count, bool allocate)
{
	unsigned int index = pipe->active_slot == 1 ? 1 : 0;
	struct qcom_dpu_scanout *frame = &pipe->scanout[index];
	device *dev = dpu_dma_device(pipe->dpu);
	size_t total = 0;
	int r;

	if (count > DPU_MAX_SOURCES)
		return EINVAL;
	for (size_t i = 0; i < count; i++) {
		if (sizes[i] > SIZE_MAX - total)
			return EOVERFLOW;
		total += sizes[i];
	}
	if (pipe->frame_pending || pipe->stop_pending)
		return EBUSY;
	r = dpu_scanout_release_deferred(pipe);
	if (r)
		return r;
	pipe->staged_valid = false;
	pipe->staged_direct = false;
	pipe->staged_slot = 0;
	pipe->staged_size = 0;
	if (pipe->scanout_cleanup_pending) {
		r = dma_cleanup_failed_coherent(dev);
		if (r)
			return r;
		pipe->scanout_cleanup_pending = false;
	}
	for (unsigned int i = 0; i < DPU_MAX_SOURCES; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		size_t size = i < count ? sizes[i] : 0;

		/* A direct one is the client's BO: nothing is staged into it. */
		if (buffer->cpu && (!size || buffer->retiring || (allocate && buffer->direct) || buffer->size < size)) {
			r = dpu_buffer_release(dev, buffer);
			if (r)
				return r;
		}
	}
	for (size_t i = 0; allocate && i < count; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		size_t size = sizes[i];

		if (!size)
			continue;
		if (!buffer->cpu) {
			buffer->cpu = dma_alloc_noncontiguous(dev, size, &buffer->dma);
			if (!buffer->cpu) {
				int error = errno ?: ENOMEM;

				pipe->scanout_cleanup_pending = true;
				r = dma_cleanup_failed_coherent(dev);
				if (!r)
					pipe->scanout_cleanup_pending = false;
				return r ? r : error;
			}
			buffer->size = size;
		}
		if (buffer->dma > UINT32_MAX || buffer->size - 1 > UINT32_MAX - buffer->dma)
			return ERANGE;
	}
	pipe->staged_slot = index + 1;
	pipe->staged_size = total;
	return 0;
}

static int dpu_scanout_reserve(qcom_dpu_pipe *pipe, const size_t *sizes, size_t count)
{
	return dpu_scanout_begin(pipe, sizes, count, true);
}

static int dpu_buffer_import(device *dev, struct qcom_dpu_buffer *buffer,
			     const display_layer_info *info)
{
	gfx_bo *bo = buffer->bo;

	if (bo && bo->width == info->width && bo->height == info->height &&
	    bo->stride == info->stride && bo->format == info->format)
		return 0;
	gfx_bo_put(bo);
	buffer->bo = NULL;
	return gfx_bo_import_dma(dev, buffer->cpu, buffer->dma, buffer->size,
				 info->width, info->height, info->stride, info->format,
				 &buffer->bo);
}

static void dpu_copy_layer(struct qcom_dpu_buffer *buffer, const display_layer_view *layer,
			   bool corners)
{
	const display_layer_info *info = &layer->info;
	uint8_t *dest = buffer->cpu;
	int alpha = -1;

	dpu_copy_surface(dest, layer->buffer, info->stride * info->height);
	if (!corners || !info->state.opaque || !info->state.corner_radius)
		return;
	if (info->format == FORMAT_ARGB8888 || info->format == FORMAT_ABGR8888)
		alpha = 0;
	if (info->format == FORMAT_BGRA8888 || info->format == FORMAT_RGBA8888)
		alpha = 3;
	if (alpha >= 0 && info->state.corner_radius < info->height)
		for (size_t y = 0; y < info->height - info->state.corner_radius; y++)
			for (size_t x = 0; x < info->width; x++)
				dest[y * info->stride + x * 4 + alpha] = 255;
}

static int dpu_stage_copies(qcom_dpu_pipe *pipe, const display_layer_view *layers,
			    size_t count, const size_t *sizes, bool corners)
{
	gfx2d_op *ops;
	struct qcom_dpu_scanout *frame = &pipe->scanout[pipe->staged_slot - 1];
	size_t used = 0;
	int r = 0;

	pipe->staged_valid = false;
	if (!count) {
		pipe->staged_valid = true;
		return 0;
	}
	ops = calloc(count * 2, sizeof(*ops));
	if (!ops)
		return ENOMEM;
	for (size_t i = 0; i < count; i++) {
		const display_layer_info *info = &layers[i].info;
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		gfx_bo *source = layers[i].bo;
		size_t body = info->height;

		if (!sizes[i])
			continue;
		if (!source) {
			dpu_copy_layer(buffer, &layers[i], corners);
			continue;
		}
		if (source->cpu != layers[i].buffer || source->width != info->width ||
		    source->height != info->height || source->stride != info->stride ||
		    source->format != info->format) {
			r = EINVAL;
			goto out;
		}
		if (!source->uncached && !(source->cpu_managed && source->gpu_dirty)) {
			r = gfx_bo_cpu_acquire(source);
			if (r)
				goto out;
			dpu_copy_layer(buffer, &layers[i], corners);
			continue;
		}
		r = dpu_buffer_import(dpu_dma_device(pipe->dpu), buffer, info);
		if (r)
			goto out;
		bool opaque = corners && info->state.opaque && info->state.corner_radius &&
			(info->format == FORMAT_ARGB8888 || info->format == FORMAT_ABGR8888 ||
			 info->format == FORMAT_RGBA8888 || info->format == FORMAT_BGRA8888);
		if (opaque)
			body -= MIN(body, (size_t)info->state.corner_radius);
		if (body)
			ops[used++] = (gfx2d_op) { .src = source, .dst = buffer->bo,
				.cmd = { .op = opaque ? GFX2D_BLEND : GFX2D_COPY,
					.flags = opaque ? GFX2D_SRC_OPAQUE : 0, .alpha = 255,
					.from = { 0, 0, info->width, body },
					.to = { 0, 0, info->width, body } } };
		if (body < info->height)
			ops[used++] = (gfx2d_op) { .src = source, .dst = buffer->bo,
				.cmd = { .op = GFX2D_COPY,
					.from = { 0, body, info->width, info->height - body },
					.to = { 0, body, info->width, info->height - body } } };
	}
	/* The batch returns only after its GPU fence and cache transition. */
	if (used)
		r = gfx2d_accelerate_batch(ops, used);
	if (r == ENOTSUP || r == EBUSY) {
		for (size_t i = 0; i < count; i++)
			if (sizes[i] && layers[i].bo) {
				r = gfx_bo_cpu_acquire(layers[i].bo);
				if (r)
					goto out;
				dpu_copy_layer(&frame->buffers[i], &layers[i], corners);
			}
		r = 0;
	}
	if (r)
		goto out;
	for (size_t i = 0; i < count; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];

		if (!sizes[i])
			continue;
		dma_sync_single_for_device(dpu_dma_device(pipe->dpu), buffer->dma,
					  sizes[i], DMA_TO_DEVICE);
	}
	pipe->staged_valid = true;
out:
	free(ops);
	return r;
}

int dpu_scanout_stage(qcom_dpu_pipe *pipe, const display_layer_view *layer)
{
	size_t size = layer->info.stride * layer->info.height;
	int r = dpu_scanout_reserve(pipe, &size, 1);

	return r ? r : dpu_stage_copies(pipe, layer, 1, &size, false);
}

int dpu_scanout_stage_layers(qcom_dpu_pipe *pipe, const display_layer_view *layers,
			    size_t count, const dpu_plane_plan *plan)
{
	int r;

	if (count > DPU_MAX_SOURCES || count != plan->layers)
		return EINVAL;
	r = dpu_scanout_reserve(pipe, plan->sizes, plan->layers);
	return r ? r : dpu_stage_copies(pipe, layers, count, plan->sizes, true);
}

static int dpu_direct_layer_map(device *dev, const display_layer_view *layer,
					 size_t size, dma_addr_t *address)
{
	const display_layer_info *info = &layer->info;
	gfx_bo *bo = layer->bo;
	display_layer_geometry geometry = info->geometry;
	size_t bytes = color_format_bytes(info->format);

	if (!bo || !gfx_bo_scanout_eligible(bo, dev) || bo->cpu != layer->buffer ||
		display_layer_geometry_normalize(&geometry, info->width, info->height) ||
		geometry.source_x || geometry.source_y ||
		geometry.source_width != info->width || geometry.source_height != info->height ||
		geometry.destination_width != info->width || geometry.destination_height != info->height ||
		bo->width != info->width || bo->height != info->height ||
		bo->stride != info->stride || bo->format != info->format ||
		(info->height && info->stride > SIZE_MAX / info->height) ||
		size != info->stride * info->height || size > bo->size || !bytes || info->stride % 4U ||
		info->stride < info->width * bytes || bo->dma_address % 4U)
		return EINVAL;
	if (gfx_bo_dma_map(bo, dev, address))
		return ENOTSUP;
	if (!*address || *address == UINT64_MAX || *address > UINT32_MAX ||
		(size && size - 1 > UINT32_MAX - *address)) {
		gfx_bo_dma_unmap(bo, dev);
		return ERANGE;
	}
	return 0;
}

bool dpu_scanout_needs_clean(const gfx_bo *bo)
{
	return !bo->cpu_managed || !__atomic_load_n(&bo->gpu_dirty, __ATOMIC_ACQUIRE);
}

int dpu_scanout_bind_layers(qcom_dpu_pipe *pipe, const display_layer_view *layers,
				    size_t count, const dpu_plane_plan *plan)
{
	struct qcom_dpu_scanout *frame;
	device *dev;
	int r;

	if (!pipe || !pipe->dpu || !layers || !plan || count > DPU_MAX_SOURCES ||
		count != plan->layers)
		return EINVAL;
	dev = dpu_dma_device(pipe->dpu);
	r = dpu_scanout_begin(pipe, plan->sizes, plan->layers, false);
	if (r)
		return r;
	pipe->staged_direct = true;
	frame = &pipe->scanout[pipe->staged_slot - 1];
	for (size_t i = 0; i < count; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		const display_layer_view *layer = &layers[i];

		if (!plan->sizes[i])
			continue;
		{
			dma_addr_t address;
			r = dpu_buffer_release(dev, buffer);
			if (r) {
				goto fail;
			}
			r = dpu_direct_layer_map(dev, layer, plan->sizes[i], &address);
			if (r)
				goto fail;
			r = gfx_bo_scanout_acquire(layer->bo, pipe);
			if (r) {
				gfx_bo_dma_unmap(layer->bo, dev);
				goto fail;
			}
			gfx_bo_get(layer->bo);
			*buffer = (struct qcom_dpu_buffer) {
				.cpu = layer->bo->cpu,
				.bo = layer->bo,
				.scanout_owner = pipe,
				.dma = address,
				.size = plan->sizes[i],
				.direct = true,
			};
		}
		if (dpu_scanout_needs_clean(layer->bo))
			dma_sync_single_for_device(dev, buffer->dma, buffer->size, DMA_TO_DEVICE);
	}
	pipe->staged_valid = true;
	return 0;
fail:
	(void)dpu_scanout_abort_direct(pipe);
	return r;
}

int dpu_scanout_abort_direct(qcom_dpu_pipe *pipe)
{
	device *dev;
	struct qcom_dpu_scanout *frame;
	int r, first = 0;

	if (!pipe || !pipe->dpu)
		return EINVAL;
	if (!pipe->staged_direct)
		return 0;
	if (pipe->frame_pending)
		return EBUSY;
	dev = dpu_dma_device(pipe->dpu);
	frame = pipe->staged_slot ? &pipe->scanout[pipe->staged_slot - 1] : NULL;
	if (frame)
		for (unsigned int i = 0; i < DPU_MAX_SOURCES; i++) {
			r = dpu_buffer_release(dev, &frame->buffers[i]);
			if (r && !first)
				first = r;
		}
	if (first)
		return first;
	pipe->staged_slot = 0;
	pipe->staged_size = 0;
	pipe->staged_valid = false;
	pipe->staged_direct = false;
	return 0;
}

int dpu_scanout_release(qcom_dpu_pipe *pipe)
{
	device *dev;
	int r, first = 0;

	if (!pipe || !pipe->dpu)
		return EINVAL;
	if (pipe->mode_on || pipe->frame_pending || (pipe->split_peer && pipe->split_peer->mode_on))
		return EBUSY;
	dev = dpu_dma_device(pipe->dpu);
	if (pipe->scanout_cleanup_pending) {
		r = dma_cleanup_failed_coherent(dev);
		if (r)
			return r;
		pipe->scanout_cleanup_pending = false;
	}
	r = dpu_scanout_release_deferred(pipe);
	if (r)
		first = r;
	for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++) {
		for (unsigned int j = 0; j < DPU_MAX_SOURCES; j++) {
			r = dpu_buffer_release(dev, &pipe->scanout[i].buffers[j]);
			if (r && !first)
				first = r;
		}
		if (!first && pipe->active_slot == i + 1) {
			pipe->active_slot = 0;
			pipe->active_dma = UINT64_MAX;
			pipe->active_size = 0;
		}
	}
	if (first)
		return first;
	pipe->staged_slot = pipe->pending_slot = 0;
	pipe->staged_size = pipe->pending_size = 0;
	pipe->staged_valid = false;
	pipe->staged_direct = false;
	return 0;
}
