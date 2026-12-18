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

bool dpu_handoff_can_refresh(const qcom_dpu_pipe *pipe)
{
	const qcom_dpu_variant *v = pipe->dpu->variant;

	if (pipe->video_mode)
		return true;
	/* Autonomous command transfers run from the master INTF only;
	 * independent interfaces would need synchronized triggers. */
	return v->cmd_handoff_autorefresh && !pipe->split_owner &&
	       (!pipe->split_peer || pipe->single_intf_split) &&
	       pipe->intf_id < v->intf_count && v->intf[pipe->intf_id] &&
	       (dpu_read(pipe->dpu, v->intf[pipe->intf_id] + INTF_TE_ENABLE) & 1);
}

static bool dpu_handoff_supported(display_crtc *crtc, const display_timing *timing)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;

	return pipe && timing && pipe->bound && pipe->mode_on && dpu_handoff_can_refresh(pipe) &&
	       !pipe->handoff_bound && pipe->timing.hdisplay == timing->hdisplay &&
	       pipe->timing.vdisplay == timing->vdisplay;
}

/*
 * The first page of [address, address + size) the DPU's domain translates
 * other than to itself, or UINT64_MAX when every page is unmapped or an
 * identity mapping.
 */
static uint64_t dpu_handoff_foreign(device *dma_dev, uint64_t address, uint64_t size)
{
	for (uint64_t at = address; at - address < size; at += PAGE_SIZE) {
		uint64_t pa = iommu_iova_to_phys_device(dma_dev, at);

		if (pa != UINT64_MAX && pa != at)
			return at;
	}
	return UINT64_MAX;
}

/* The DMA device whose domain scans a handoff frame, NULL when it bypasses. */
static device *dpu_handoff_translated(qcom_dpu_pipe *pipe)
{
	device *dma_dev = dpu_dma_device(pipe->dpu);

	if (!dma_dev || !iommu_device_is_attached(dma_dev))
		return NULL;
	return iommu_device_dma_direct(dma_dev) ? NULL : dma_dev;
}

/*
 * The frame is scanned through an identity mapping at handoff. The firmware
 * allocates it late, so keep its addresses out of the DPU domain's dynamic
 * IOVA space as soon as it exists; never replace a mapping already there.
 */
static int dpu_handoff_reserve(display_crtc *crtc, mm_pinned_region *memory)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;
	uint64_t address, size, foreign;
	device *dma_dev;
	int r;

	if (!pipe || !memory)
		return EINVAL;
	dma_dev = dpu_handoff_translated(pipe);
	if (!dma_dev)
		return 0;
	address = mm_pinned_phys(memory);
	size = round_up(mm_pinned_size(memory), PAGE_SIZE);
	if (address > UINT32_MAX || size > (uint64_t)UINT32_MAX + 1 - address)
		return EBUSY;
	r = iommu_reserve_iova_device(dma_dev, address, size);
	if (r == EBUSY) {
		foreign = dpu_handoff_foreign(dma_dev, address, size);
		dev_dbg(pipe->dpu->dev,
			"handoff frame %#llx+%#llx is in use in %s's IOVA space%s%#llx",
			 (unsigned long long)address, (unsigned long long)size, dma_dev->id,
			 foreign == UINT64_MAX ? " (reserved or claimed)" : " from ",
			 (unsigned long long)(foreign == UINT64_MAX ? 0 : foreign));
	}
	return r;
}

static int dpu_handoff_unreserve(display_crtc *crtc, mm_pinned_region *memory)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;
	device *dma_dev;
	int r;

	if (!pipe || !memory)
		return EINVAL;
	dma_dev = dpu_handoff_translated(pipe);
	if (!dma_dev)
		return 0;
	r = iommu_unreserve_iova_device(dma_dev, mm_pinned_phys(memory),
					round_up(mm_pinned_size(memory), PAGE_SIZE));
	return r == ENOENT ? 0 : r;
}

static int dpu_handoff_prepare(display_crtc *crtc, const display_timing *timing,
			       const display_handoff_frame *frame, void **prepared)
{
	qcom_dpu_pipe *pipe = crtc ? crtc->private : NULL;
	const display_mode *mode = frame ? &frame->mode : NULL;
	dpu_handoff *handoff;
	uint64_t address, size, foreign;
	device *dma_dev;
	int r, matches;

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
	if (!r) {
		handoff->mapped = true;
		return 0;
	}
	if (r != EEXIST)
		return r;
	/* Already scanned through this very identity mapping: use it, never unmap it. */
	matches = iommu_mapping_matches_device(dma_dev, address, address, handoff->size, IOMMU_READ);
	if (!matches)
		return 0;
	foreign = dpu_handoff_foreign(dma_dev, address, handoff->size);
	if (foreign != UINT64_MAX)
		dev_warn(pipe->dpu->dev, "handoff frame %#llx+%#zx overlaps %s's mapping at %#llx",
			 (unsigned long long)address, handoff->size, dma_dev->id,
			 (unsigned long long)foreign);
	else
		dev_warn(pipe->dpu->dev, "handoff frame %#llx+%#zx is already mapped in %s: %s",
			 (unsigned long long)address, handoff->size, dma_dev->id,
			 matches == EEXIST ? "identity with other attributes" :
			 matches == ENOENT ? "partly" : "cannot confirm the attributes");
	return EEXIST;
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
	qcom_dpu_pipe *pipe = handoff ? handoff->pipe : NULL;
	device *dma_dev;
	int r;

	(void)crtc;
	if (!handoff || !pipe->handoff_bound)
		return EINVAL;
	/* A command panel gets one last frame and no autorefresh. A failure
	 * leaves the interface quiesced and aborts the handoff. */
	if (!pipe->video_mode) {
		r = dpu_handoff_last_frame(pipe);
		if (r) {
			dev_warn(pipe->dpu->dev, "INTF_%u handoff: last command frame failed: %s",
				 pipe->intf_id, strerror(r));
			return r;
		}
		dev_dbg(pipe->dpu->dev, "INTF_%u handoff: autorefresh off, last frame sent",
			pipe->intf_id);
	}
	dma_dev = dpu_dma_device(pipe->dpu);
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
	.reserve = dpu_handoff_reserve,
	.unreserve = dpu_handoff_unreserve,
};
