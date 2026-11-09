// SPDX-License-Identifier: LGPL-3.0-or-later
#include <stdlib.h>
#include <kernel/power/opp.h>
#include "../format.h"
#include "../mdss-perf.h"
#include "internal.h"
#include "perf.h"

struct dpu_perf_owner {
	struct qcom_mdss_vote *vote;
	struct dpu_perf_demand held;
};

struct qcom_dpu_perf {
	mutex lock;
	device_opp *opp;
	clk *core;
	clk *lut;
	struct qcom_mdss_bus *bus;
	struct qcom_mdss_vote *binding;
	unsigned int handoff_pending;
	uint64_t maximum_rate;
	uint64_t firmware_rate;
	struct dpu_perf_owner pipes[QCOM_DPU_MAX_PIPES];
	qcom_dpu_pipe *retiring;
	bool core_on;
	bool lut_on;
};

static uint64_t divide_up(uint64_t value, uint64_t divisor)
{
	return value / divisor + !!(value % divisor);
}

static int perf_handoff(qcom_dpu *dpu)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	bool attempted;
	int r;

	/* Keep the parent's core lease until the sibling LUT gate has retired. */
	if (perf->handoff_pending & BIT(1)) {
		r = qcom_mdss_handoff_core_clock(dpu->mdss, perf->lut, &attempted);
		if (r) {
			perf->handoff_pending = attempted ? BIT(1) : 0;
			return r;
		}
		perf->handoff_pending &= ~BIT(1);
	}
	if (perf->handoff_pending & BIT(0)) {
		r = qcom_mdss_handoff_core_clock(dpu->mdss, perf->core, &attempted);
		if (r) {
			perf->handoff_pending = attempted ? BIT(0) : 0;
			return r;
		}
		perf->handoff_pending &= ~BIT(0);
	}
	return 0;
}

int dpu_perf_check(qcom_dpu_pipe *pipe, const display_timing *mode,
		   const display_layer_view *layer, struct dpu_perf_demand *demand)
{
	qcom_dpu *dpu = pipe->dpu;
	qcom_mdp_format format;
	uint32_t width = 0, height = 0, bytes = 0;

	memset(demand, 0, sizeof(*demand));
	if (!dpu->perf)
		return dpu->perf_required ? ENOTSUP : 0;
	if (dpu->perf->handoff_pending || !dpu->perf->opp || !dpu->perf->binding)
		return EBUSY;
	if (layer) {
		if (layer->info.width > UINT32_MAX || layer->info.height > UINT32_MAX ||
		    qcom_mdp_format_from_color(layer->info.format, &format))
			return ENOTSUP;
		width = (uint32_t)layer->info.width;
		height = (uint32_t)layer->info.height;
		bytes = format.bytes;
	}
	return dpu_perf_calculate(dpu->variant->perf, mode, pipe->split_peer ? 2 : 1,
				  dpu->perf->maximum_rate, width, height, height, bytes, demand);
}

static int perf_rate(qcom_dpu *dpu, qcom_dpu_pipe *exclude, uint64_t *rate)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	uint64_t wanted = 0;

	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		if (&dpu->pipes[i] == exclude)
			continue;
		wanted = MAX(wanted, perf->pipes[i].held.core_hz);
	}
	if (!wanted) {
		*rate = 0;
		return 0;
	}
	return device_opp_find_ceil(perf->opp, wanted, rate);
}

static int perf_park(clk *clock)
{
	bool idle;
	int r;

	if (!clock)
		return 0;
	r = clk_is_quiesced(clock, &idle);
	if (r || idle)
		return r;
	return qcom_mdss_handoff_clock(clock, NULL, NULL, 0, true, NULL);
}

static int perf_clock(qcom_dpu *dpu, uint64_t rate)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	int r;

	if (qcom_mdss_firmware_owned(dpu->mdss))
		return rate && rate <= perf->firmware_rate ? 0 : EBUSY;
	if (device_opp_needs_retry(perf->opp)) {
		r = device_opp_retry(perf->opp);
		if (r)
			return r;
	}
	if (!rate) {
		if (perf->lut_on) {
			clk_disable_unprepare(perf->lut);
			perf->lut_on = false;
		}
		if (perf->core_on) {
			clk_disable_unprepare(perf->core);
			perf->core_on = false;
		}
		/* Retry a failed void disable/park while the old corner is held. */
		r = perf_park(perf->lut);
		if (!r)
			r = perf_park(perf->core);
		if (r)
			return r;
		return device_opp_set_rate(perf->opp, 0);
	}
	r = device_opp_set_rate(perf->opp, rate);
	if (r)
		return r;
	if (!perf->core_on) {
		r = clk_prepare_enable(perf->core);
		if (r)
			return r;
		perf->core_on = true;
	}
	if (perf->lut && !perf->lut_on) {
		r = clk_prepare_enable(perf->lut);
		if (r)
			return r;
		perf->lut_on = true;
	}
	return 0;
}

/*
 * The firmware's scanout runs on the core clock at its rate: keep both,
 * holding the clock and the level its rate needs, until the native output
 * asks for its own.
 */
static int perf_adopt(qcom_dpu *dpu)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	uint64_t rate;
	int r = device_opp_adopt(perf->opp, &rate);

	if (r)
		return r;
	perf->firmware_rate = rate;
	r = clk_prepare_enable(perf->core);
	if (r)
		return r;
	perf->core_on = true;
	if (perf->lut) {
		r = clk_prepare_enable(perf->lut);
		if (r)
			return r;
		perf->lut_on = true;
	}
	dev_info(dpu->dev, "keeping the firmware's core clock at %llu Hz", (unsigned long long)rate);
	return 0;
}

/* Once the native output holds the firmware's scanout, the boot framebuffer goes. */
int dpu_perf_retire_firmware(qcom_dpu *dpu)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	clk *owned[2] = { perf ? perf->core : NULL, perf ? perf->lut : NULL };

	return dpu->mdss ? qcom_mdss_retire_firmware(dpu->mdss, owned, ARRAY_SIZE(owned)) : 0;
}

int dpu_perf_complete_firmware(qcom_dpu *dpu)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	clk *owned[2] = { perf ? perf->core : NULL, perf ? perf->lut : NULL };

	return dpu->mdss ? qcom_mdss_queue_firmware_retire(dpu->mdss, owned, ARRAY_SIZE(owned)) : 0;
}

int dpu_perf_check_firmware(qcom_dpu_pipe *pipe, const display_timing *mode)
{
	qcom_dpu *dpu = pipe->dpu;
	struct dpu_perf_demand demand;
	int r;

	if (!dpu->perf)
		return dpu->perf_required ? ENOTSUP : 0;
	r = dpu_perf_calculate(dpu->variant->perf, mode, pipe->split_peer ? 2 : 1,
			       dpu->perf->maximum_rate, mode->hdisplay, mode->vdisplay,
			       mode->vdisplay, 4, &demand);
	if (r)
		return r;
	if (demand.core_hz > dpu->perf->firmware_rate) {
		dev_info(dpu->dev, "firmware core clock: actual %llu expected at least %llu",
			 (unsigned long long)dpu->perf->firmware_rate, (unsigned long long)demand.core_hz);
		return ENXIO;
	}
	return 0;
}

int dpu_perf_check_layers(qcom_dpu_pipe *pipe, const display_timing *mode,
			 const display_layer_view *layers, size_t count,
			 struct dpu_perf_demand *demand)
{
	qcom_dpu *dpu = pipe->dpu;
	struct qcom_dpu_perf *perf = dpu->perf;
	uint64_t total = 0;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);
	int r;

	r = dpu_perf_check(pipe, mode, NULL, demand);
	if (r || !perf)
		return r;
	for (size_t i = 0; i < count; i++) {
		struct dpu_perf_demand layer;
		display_layer_view clipped = layers[i];

		if (!clipped.info.state.visible || !clipped.info.state.opacity)
			continue;
		if (clipped.info.width > UINT32_MAX || clipped.info.height > UINT32_MAX)
			return ENOTSUP;
		int64_t x = clipped.info.state.x, y = clipped.info.state.y;
		if (x >= mode->hdisplay || y >= mode->vdisplay ||
		    x <= -(int64_t)clipped.info.width || y <= -(int64_t)clipped.info.height)
			continue;
		int64_t right = MIN(x + (int64_t)clipped.info.width, mode->hdisplay);
		int64_t bottom = MIN(y + (int64_t)clipped.info.height, mode->vdisplay);

		x = MAX(x, 0), y = MAX(y, 0);
		if (right <= x || bottom <= y)
			continue;
		clipped.info.width = right - x;
		clipped.info.height = bottom - y;
		r = dpu_perf_check(pipe, mode, &clipped, &layer);
		if (r)
			return r;
		if (layer.bytes_per_second > UINT64_MAX - demand->bytes_per_second)
			return EOVERFLOW;
		demand->bytes_per_second += layer.bytes_per_second;
		demand->core_hz = MAX(demand->core_hz, layer.core_hz);
		demand->full_core_hz = MAX(demand->full_core_hz, layer.full_core_hz);
	}
	if (index >= dpu->variant->pipe_count || pipe->split_owner)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&perf->lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		uint64_t bandwidth = perf->pipes[i].held.bytes_per_second;

		if (i == index)
			bandwidth = MAX(bandwidth, demand->bytes_per_second);
		if (bandwidth > UINT64_MAX - total) {
			r = EOVERFLOW;
			break;
		}
		total += bandwidth;
	}
	if (!r && divide_up(total, 1000) > dpu->variant->perf->max_bandwidth_kbps)
		r = ERANGE;
	mutex_unlock(&perf->lock);
	return r;
}

int dpu_perf_prepare_layers(qcom_dpu_pipe *pipe, const display_timing *mode,
			   const display_layer_view *layers, size_t count)
{
	qcom_dpu *dpu = pipe->dpu;
	struct qcom_dpu_perf *perf = dpu->perf;
	struct dpu_perf_demand demand;
	struct dpu_perf_owner *owner;
	uint64_t total = 0, rate;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);
	int r = dpu_perf_check_layers(pipe, mode, layers, count, &demand);

	if (r || !perf)
		return r;
	(void)mutex_lock_uninterruptible(&perf->lock);
	if (perf->retiring) {
		r = EBUSY;
		goto out;
	}
	owner = &perf->pipes[index];
	demand.bytes_per_second = MAX(demand.bytes_per_second, owner->held.bytes_per_second);
	demand.core_hz = MAX(demand.core_hz, owner->held.core_hz);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		uint64_t bandwidth = i == index ? demand.bytes_per_second :
				     perf->pipes[i].held.bytes_per_second;

		if (bandwidth > UINT64_MAX - total) {
			r = EOVERFLOW;
			goto out;
		}
		total += bandwidth;
	}
	if (divide_up(total, 1000) > dpu->variant->perf->max_bandwidth_kbps) {
		r = ERANGE;
		goto out;
	}
	if (!owner->vote) {
		r = qcom_mdss_bus_vote_get(perf->bus, &owner->vote);
		if (r)
			goto out;
	}
	owner->held = demand;
	r = qcom_mdss_bus_reserve(owner->vote, divide_up(demand.bytes_per_second, 1000),
				   demand.bytes_per_second ? dpu->variant->perf->min_dram_kbps : 0);
	if (r)
		goto out;
	r = perf_rate(dpu, NULL, &rate);
	if (!r)
		r = perf_clock(dpu, rate);
out:
	mutex_unlock(&perf->lock);
	return r;
}

int dpu_perf_prepare(qcom_dpu_pipe *pipe, const display_timing *mode,
		     const display_layer_view *layer)
{
	return dpu_perf_prepare_layers(pipe, mode, layer, layer ? 1 : 0);
}

int dpu_perf_stop(qcom_dpu_pipe *pipe)
{
	qcom_dpu *dpu = pipe->dpu;
	struct qcom_dpu_perf *perf = dpu->perf;
	struct dpu_perf_owner *owner;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);
	uint64_t rate;
	int r;

	if (!perf)
		return 0;
	if (pipe->mode_on || pipe->frame_pending ||
	    (pipe->split_peer && pipe->split_peer->mode_on))
		return EBUSY;
	if (index >= dpu->variant->pipe_count || pipe->split_owner)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&perf->lock);
	owner = &perf->pipes[index];
	if (!owner->vote) {
		r = 0;
		goto out;
	}
	if (perf->retiring && perf->retiring != pipe) {
		r = EBUSY;
		goto out;
	}
	perf->retiring = pipe;
	r = perf_rate(dpu, pipe, &rate);
	if (r) {
		perf->retiring = NULL;
		goto out;
	}
	r = perf_clock(dpu, rate);
	if (r) {
		perf->retiring = NULL;
		goto out;
	}
	r = qcom_mdss_bus_vote_put(&owner->vote);
	if (r) {
		perf->retiring = NULL;
		goto out;
	}
	memset(&owner->held, 0, sizeof(owner->held));
	perf->retiring = NULL;
out:
	mutex_unlock(&perf->lock);
	return r;
}

bool dpu_perf_manages_clock(qcom_dpu *dpu, clk *clock)
{
	struct qcom_dpu_perf *perf = dpu->perf;

	return perf && (perf->core->hw == clock->hw ||
			(perf->lut && perf->lut->hw == clock->hw));
}

bool dpu_perf_busy(qcom_dpu_pipe *pipe)
{
	qcom_dpu *dpu = pipe->dpu;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);

	return dpu->perf && index < dpu->variant->pipe_count && dpu->perf->pipes[index].vote;
}

int dpu_perf_release(qcom_dpu *dpu)
{
	struct qcom_dpu_perf *perf = dpu->perf;
	int r;

	if (!perf)
		return 0;
	r = perf_handoff(dpu);
	if (r)
		return r;
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		if (dpu->pipes[i].split_owner)
			continue;
		r = dpu_perf_stop(&dpu->pipes[i]);
		if (r)
			return r;
	}
	if ((perf->core && (perf->core->enable_count || perf->core->prepare_count)) ||
	    (perf->lut && (perf->lut->enable_count || perf->lut->prepare_count)))
		return EBUSY;
	r = qcom_mdss_bus_vote_put(&perf->binding);
	if (r)
		return r;
	r = device_opp_put(&perf->opp);
	if (r)
		return r;
	clk_put(perf->lut);
	clk_put(perf->core);
	free(perf);
	dpu->perf = NULL;
	return 0;
}

int dpu_perf_init(qcom_dpu *dpu, struct qcom_mdss_bus *bus)
{
	struct qcom_dpu_perf *perf;
	int r;

	if (!dpu->perf_required)
		return 0;
	if (!dpu->variant->perf)
		return ENOTSUP;
	perf = zalloc(sizeof(*perf));
	if (!perf)
		return ENOMEM;
	mutex_init(&perf->lock, "dpu-performance");
	perf->bus = bus;
	dpu->perf = perf;
	r = qcom_mdss_bus_vote_get(bus, &perf->binding);
	if (r)
		goto fail;
	perf->core = clk_get(dpu->dev, "core");
	if (!perf->core) {
		r = errno ? errno : ENODEV;
		goto fail;
	}
	errno = 0;
	perf->lut = clk_get_optional(dpu->dev, "lut");
	if (!perf->lut && errno) {
		r = errno;
		goto fail;
	}
	r = device_opp_get(dpu->dev, "core", &perf->opp);
	if (r)
		goto fail;
	r = device_opp_get_max_rate(perf->opp, &perf->maximum_rate);
	if (r)
		goto fail;
	if (dpu->mdss && qcom_mdss_firmware_scanout(dpu->mdss)) {
		r = perf_adopt(dpu);
		if (r)
			goto fail;
	} else if (dpu->mdss) {
		perf->handoff_pending = BIT(0) | (perf->lut ? BIT(1) : 0);
		r = perf_handoff(dpu);
		if (r)
			goto fail;
	}
	return 0;
fail:
	/* The caller retries checked release with every acquired owner intact. */
	return r;
}
