// SPDX-License-Identifier: LGPL-3.0-or-later
/* Imported layer storage may change as soon as its commit returns. */
#include "internal.h"

int dpu_scanout_stage(qcom_dpu_pipe *pipe, const display_layer_view *layer)
{
	unsigned int index = pipe->active_slot == 1 ? 1 : 0;
	struct qcom_dpu_scanout *slot = &pipe->scanout[index];
	device *dma_dev = dpu_dma_device(pipe->dpu);
	size_t size = layer->info.stride * layer->info.height;
	int r;

	if (pipe->frame_pending || pipe->stop_pending)
		return EBUSY;
	pipe->staged_valid = false;
	pipe->staged_slot = 0;
	pipe->staged_size = 0;
	if (pipe->scanout_cleanup_pending) {
		r = dma_cleanup_failed_coherent(dma_dev);
		if (r)
			return r;
		pipe->scanout_cleanup_pending = false;
	}
	if (slot->cpu && (slot->retiring || slot->size < size)) {
		slot->retiring = true;
		r = dma_free_coherent_checked(dma_dev, slot->size, slot->cpu, slot->dma);
		if (r)
			return r;
		*slot = (struct qcom_dpu_scanout) { 0 };
	}
	if (!slot->cpu) {
		slot->cpu = dma_alloc_coherent(dma_dev, size, &slot->dma);
		if (!slot->cpu) {
			int error = errno ?: ENOMEM;

			pipe->scanout_cleanup_pending = true;
			r = dma_cleanup_failed_coherent(dma_dev);
			if (!r)
				pipe->scanout_cleanup_pending = false;
			return r ? r : error;
		}
		slot->size = size;
	}
	if (slot->dma > UINT32_MAX || slot->size - 1 > UINT32_MAX - slot->dma)
		return ERANGE;
	memcpy(slot->cpu, layer->buffer, size);
	dma_sync_single_for_device(dma_dev, slot->dma, size, DMA_TO_DEVICE);
	pipe->staged_slot = index + 1;
	pipe->staged_size = size;
	pipe->staged_valid = true;
	return 0;
}

int dpu_scanout_release(qcom_dpu_pipe *pipe)
{
	device *dma_dev;
	int r;

	if (!pipe || !pipe->dpu)
		return EINVAL;
	if (pipe->mode_on || pipe->frame_pending || (pipe->split_peer && pipe->split_peer->mode_on))
		return EBUSY;
	dma_dev = dpu_dma_device(pipe->dpu);
	if (pipe->scanout_cleanup_pending) {
		r = dma_cleanup_failed_coherent(dma_dev);
		if (r)
			return r;
		pipe->scanout_cleanup_pending = false;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++) {
		struct qcom_dpu_scanout *slot = &pipe->scanout[i];

		if (!slot->cpu)
			continue;
		slot->retiring = true;
		r = dma_free_coherent_checked(dma_dev, slot->size, slot->cpu, slot->dma);
		if (r)
			return r;
		*slot = (struct qcom_dpu_scanout) { 0 };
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
