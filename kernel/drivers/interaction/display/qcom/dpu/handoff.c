// SPDX-License-Identifier: LGPL-3.0-or-later
/* Native scanout of a retained firmware framebuffer across machine handoff. */

#define TAG "qcom-dpu"
#include "internal.h"
#include <stdlib.h>
#include <kernel/soc/iommu.h>
#include <kernel/interaction/display/display-handoff.h>

typedef struct dpu_handoff {
	qcom_dpu_pipe *pipe;
	uint64_t address;
	size_t size;
	uint32_t stride;
	qcom_dpu_handoff_saved saved;
	bool mapped;
} dpu_handoff;

static bool dpu_handoff_supported(display_crtc *crtc, const display_timing *timing)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;

	return pipe && timing && pipe->bound && pipe->mode_on && pipe->video_mode &&
	       !pipe->handoff_bound && pipe->timing.hdisplay == timing->hdisplay &&
	       pipe->timing.vdisplay == timing->vdisplay;
}

static int dpu_handoff_prepare(display_crtc *crtc, const display_timing *timing,
			       const display_handoff_frame *frame, void **prepared)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;
	const display_mode *mode = frame ? &frame->mode : NULL;
	dpu_handoff *handoff;
	uint64_t address, size;
	device *dma_dev;
	int r;

	*prepared = NULL;
	if (!frame || !frame->memory || !dpu_handoff_supported(crtc, timing))
		return ENOTSUP;
	if (mode->format != FORMAT_BGRA8888 || mode->width != timing->hdisplay ||
	    mode->height != timing->vdisplay || mode->stride < mode->width * 4 ||
	    mode->stride > UINT16_MAX)
		return ENOTSUP;
	/* SSPP addresses are 32-bit and must equal the PA once the SMMU bypasses. */
	address = mm_pinned_phys(frame->memory);
	size = (uint64_t)mode->stride * mode->height;
	if (size > mm_pinned_size(frame->memory) || address > UINT32_MAX ||
	    size > (uint64_t)UINT32_MAX + 1 - address)
		return ERANGE;
	handoff = zalloc(sizeof(*handoff));
	if (!handoff)
		return ENOMEM;
	handoff->pipe = pipe;
	handoff->address = address;
	handoff->size = round_up(size, PAGE_SIZE);
	handoff->stride = (uint32_t)mode->stride;
	*prepared = handoff;
	/* Not a DMA API mapping: it outlives the DPU's handoff unmapping until
	 * the SMMU stops translating, then the same address is the PA. Mapping
	 * allocates, so it must precede the memory map the loader exits with. */
	dma_dev = dpu_dma_device(pipe->dpu);
	if (!iommu_device_is_attached(dma_dev))
		return 0;
	r = iommu_map_device(dma_dev, address, address, handoff->size, IOMMU_READ);
	if (!r)
		handoff->mapped = true;
	return r;
}

static int dpu_handoff_drain(display_crtc *crtc, void *prepared)
{
	dpu_handoff *handoff = prepared;
	int r;

	(void)crtc;
	if (!handoff)
		return EINVAL;
	r = dpu_handoff_bind(handoff->pipe, (uint32_t)handoff->address, handoff->stride,
			     &handoff->saved);
	if (!r)
		dev_dbg(handoff->pipe->dpu->dev, "DPU scans retained framebuffer %#llx",
			 (unsigned long long)handoff->address);
	return r;
}

static int dpu_handoff_rollback(display_crtc *crtc, void *prepared)
{
	dpu_handoff *handoff = prepared;
	int r = 0;

	(void)crtc;
	if (!handoff)
		return EINVAL;
	if (handoff->pipe->handoff_bound)
		r = dpu_handoff_unbind(handoff->pipe, &handoff->saved);
	return r;
}

static void dpu_handoff_release(display_crtc *crtc, void *prepared)
{
	dpu_handoff *handoff = prepared;
	device *dma_dev;

	(void)crtc;
	if (!handoff || handoff->pipe->handoff_bound)
		return;
	dma_dev = dpu_dma_device(handoff->pipe->dpu);
	if (handoff->mapped &&
	    iommu_unmap_device(dma_dev, handoff->address, handoff->size) == handoff->size)
		handoff->mapped = false;
	/* A mapping that could not be removed stays reachable, not freed. */
	if (!handoff->mapped)
		free(handoff);
}

static int dpu_handoff_commit(display_crtc *crtc, void *prepared)
{
	dpu_handoff *handoff = prepared;
	device *dma_dev;

	(void)crtc;
	if (!handoff || !handoff->pipe->handoff_bound)
		return EINVAL;
	dma_dev = dpu_dma_device(handoff->pipe->dpu);
	if (dma_dev)
		__atomic_store_n(&dma_dev->dma_handoff_retained, true, __ATOMIC_RELEASE);
	return 0;
}

const display_crtc_handoff_ops dpu_crtc_handoff_ops = {
	.supported = dpu_handoff_supported,
	.prepare = dpu_handoff_prepare,
	.drain = dpu_handoff_drain,
	.rollback = dpu_handoff_rollback,
	.release = dpu_handoff_release,
	.commit = dpu_handoff_commit,
};
