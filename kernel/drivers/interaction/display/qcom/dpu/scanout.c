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
	r = dma_free_coherent_checked(dev, buffer->size, buffer->cpu, buffer->dma);
	if (!r)
		*buffer = (struct qcom_dpu_buffer) { 0 };
	return r;
}

static int dpu_scanout_reserve(qcom_dpu_pipe *pipe, const size_t *sizes, size_t count)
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
	pipe->staged_valid = false;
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

		if (buffer->cpu && (!size || buffer->retiring || buffer->size < size)) {
			r = dpu_buffer_release(dev, buffer);
			if (r)
				return r;
		}
	}
	for (size_t i = 0; i < count; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		size_t size = sizes[i];

		if (!size)
			continue;
		if (!buffer->cpu) {
			buffer->cpu = dma_alloc_noncontiguous_attrs(dev, size, &buffer->dma,
								 DMA_ATTR_SKIP_ZEROING);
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
	pipe->staged_valid = true;
	return 0;
}

int dpu_scanout_stage(qcom_dpu_pipe *pipe, const display_layer_view *layer)
{
	size_t size = layer->info.stride * layer->info.height;
	struct qcom_dpu_buffer *buffer;
	int r = dpu_scanout_reserve(pipe, &size, 1);

	if (r)
		return r;
	buffer = &pipe->scanout[pipe->staged_slot - 1].buffers[0];
	dpu_copy_surface(buffer->cpu, layer->buffer, size);
	dma_sync_single_for_device(dpu_dma_device(pipe->dpu), buffer->dma, size, DMA_TO_DEVICE);
	return 0;
}

int dpu_scanout_stage_layers(qcom_dpu_pipe *pipe, const display_layer_view *layers,
			    size_t count, const dpu_plane_plan *plan)
{
	struct qcom_dpu_scanout *frame;
	int r;

	if (count > DPU_MAX_SOURCES || count != plan->layers)
		return EINVAL;
	r = dpu_scanout_reserve(pipe, plan->sizes, plan->layers);
	if (r)
		return r;
	frame = &pipe->scanout[pipe->staged_slot - 1];
	for (size_t i = 0; i < count; i++) {
		const display_layer_info *info = &layers[i].info;
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];

		if (!plan->sizes[i])
			continue;
		uint8_t *dest = buffer->cpu;
		dpu_copy_surface(dest, layers[i].buffer, info->stride * info->height);
		if (info->state.opaque && info->state.corner_radius) {
			int alpha = -1;

			if (info->format == FORMAT_ARGB8888 || info->format == FORMAT_ABGR8888)
				alpha = 0;
			if (info->format == FORMAT_BGRA8888 || info->format == FORMAT_RGBA8888)
				alpha = 3;
			/* Only the bottom corner strip uses the surface's alpha. */
			if (alpha >= 0)
				for (size_t y = 0; y < info->height; y++)
					for (size_t x = 0; x < info->width; x += 64) {
						uint32_t pixels[64];
						uint8_t *bytes = (uint8_t *)pixels;
						size_t count = MIN(info->width - x, ARRAY_SIZE(pixels));
						size_t offset = y * info->stride + x * 4;

						memcpy(pixels, (const uint8_t *)layers[i].buffer + offset, count * 4);
						for (size_t j = 0; j < count; j++) {
							unsigned value = bytes[j * 4 + alpha];

							if (info->state.corner_radius < info->height &&
							    y < info->height - info->state.corner_radius)
								value = 255;
							bytes[j * 4 + alpha] = value;
						}
						memcpy(dest + offset, pixels, count * 4);
					}
		}
		dma_sync_single_for_device(dpu_dma_device(pipe->dpu), buffer->dma,
					  plan->sizes[i], DMA_TO_DEVICE);
	}
	return 0;
}

int dpu_scanout_release(qcom_dpu_pipe *pipe)
{
	device *dev;
	int r;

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
	for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++) {
		for (unsigned int j = 0; j < DPU_MAX_SOURCES; j++) {
			r = dpu_buffer_release(dev, &pipe->scanout[i].buffers[j]);
			if (r)
				return r;
		}
		if (pipe->active_slot == i + 1) {
			pipe->active_slot = 0;
			pipe->active_dma = UINT64_MAX;
			pipe->active_size = 0;
		}
	}
	pipe->staged_slot = pipe->pending_slot = 0;
	pipe->staged_size = pipe->pending_size = 0;
	pipe->staged_valid = false;
	return 0;
}
