// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"

static bool dpu_bus_busy(const qcom_dpu_pipe *pipe)
{
	return pipe->mode_on || pipe->crtc.enabled ||
		(pipe->encoder && pipe->encoder->enabled) ||
		pipe->frame_pending || pipe->stop_pending || pipe->dsc_hw_on;
}

int dpu_output_bus_configure(qcom_dpu_pipe *pipe, unsigned int pixels_per_clock)
{
	qcom_dpu_pipe *peer;
	bool changed;

	if (!pipe || !pipe->bound || pipe->split_owner ||
	    (pixels_per_clock != 1 && pixels_per_clock != 2))
		return EINVAL;
	if (!pipe->dpu || !pipe->dpu->variant)
		return EINVAL;
	if (pixels_per_clock == 2 && pipe->dpu->variant->core_major < 5)
		return ENOTSUP;
	peer = pipe->split_peer;
	if (peer && (!peer->bound || peer->dpu != pipe->dpu || peer->split_owner != pipe))
		return EINVAL;
	changed = (pipe->pixels_per_clock ?: 1) != pixels_per_clock ||
		(peer && (peer->pixels_per_clock ?: 1) != pixels_per_clock);
	if (changed && (dpu_bus_busy(pipe) || (peer && dpu_bus_busy(peer))))
		return EBUSY;
	pipe->pixels_per_clock = pixels_per_clock;
	if (peer)
		peer->pixels_per_clock = pixels_per_clock;
	return 0;
}

int qcom_dpu_configure_output_bus(qcom_dpu *dpu, device *dev,
				 display_encoder *encoder, unsigned int pixels_per_clock)
{
	display_pipeline *pipeline;
	uintn_t flags;
	int r = ENOENT;

	if (!dpu || !dpu->variant || !dev || !encoder)
		return EINVAL;
	pipeline = qcom_mdss_pipeline(dpu->mdss);
	if (!pipeline)
		return EINVAL;
	flags = spinlock_lock_irqsave(&pipeline->lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		if (!pipe->bound || pipe->split_owner ||
		    pipe->output_dev != dev || pipe->encoder != encoder)
			continue;
		r = dpu_output_bus_configure(pipe, pixels_per_clock);
		break;
	}
	spinlock_unlock_irqrestore(&pipeline->lock, flags);
	return r;
}
