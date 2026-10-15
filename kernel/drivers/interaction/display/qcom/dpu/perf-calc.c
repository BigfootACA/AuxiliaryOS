// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <string.h>
#include "perf.h"

static int multiply(uint64_t *value, uint64_t factor)
{
	if (factor && *value > UINT64_MAX / factor)
		return EOVERFLOW;
	*value *= factor;
	return 0;
}

static uint64_t divide_up(uint64_t value, uint64_t divisor)
{
	return value / divisor + !!(value % divisor);
}

int dpu_perf_calculate(const struct dpu_perf_cfg *cfg, const display_timing *mode,
			unsigned int mixers, uint64_t maximum_rate,
			uint32_t source_width, uint32_t source_height,
			uint32_t destination_height, uint32_t bytes,
			struct dpu_perf_demand *out)
{
	uint64_t rate, refresh, pixels, core, plane, fetch, prefill;
	uint32_t available, back_sync, blank;
	int r;

	if (!cfg || !mode || !out || !maximum_rate || !cfg->max_mixer_width ||
	    !cfg->prefill_lines || cfg->clock_margin < 100 || cfg->bandwidth_margin < 100)
		return EINVAL;
	memset(out, 0, sizeof(*out));
	if ((mixers != 1 && mixers != 2) || (mixers == 2 && !cfg->has_3d_merge))
		return ENOTSUP;
	if (!mode->clock_khz || !mode->hdisplay || !mode->vdisplay ||
	    mode->hdisplay > (uint64_t)cfg->max_mixer_width * mixers ||
	    mode->vdisplay > 4096 || mode->hsync_start < mode->hdisplay ||
	    mode->hsync_end < mode->hsync_start || mode->htotal < mode->hsync_end ||
	    mode->vsync_start < mode->vdisplay || mode->vsync_end < mode->vsync_start ||
	    mode->vtotal < mode->vsync_end || mode->vtotal <= mode->vdisplay)
		return ERANGE;
	if ((!source_width && (source_height || destination_height || bytes)) ||
	    (source_width && (!source_height || !destination_height || !bytes ||
			     source_width > mode->hdisplay || destination_height > mode->vdisplay)))
		return EINVAL;
	rate = divide_up((uint64_t)mode->clock_khz * 1000, mixers);
	if (rate > maximum_rate)
		return ERANGE;
	pixels = (uint64_t)mode->htotal * mode->vtotal;
	refresh = divide_up((uint64_t)mode->clock_khz * 1000, pixels);
	core = (uint64_t)mode->hdisplay * mode->vtotal;
	r = multiply(&core, refresh);
	if (r)
		return r;
	if (source_width && source_height > destination_height) {
		plane = (uint64_t)source_width * mode->vtotal;
		r = multiply(&plane, refresh);
		if (!r)
			r = multiply(&plane, source_height);
		if (r)
			return r;
		core = MAX(core, divide_up(plane, destination_height));
	}
	/* Timing capacity and active processing margins are separate bounds. */
	r = multiply(&core, cfg->clock_margin);
	if (r)
		return r;
	core = divide_up(core, 100);
	if (divide_up(core, mixers) > maximum_rate)
		return ERANGE;
	out->full_core_hz = core;
	out->core_hz = MIN(core, maximum_rate);
	if (!source_width)
		return 0;
	fetch = (uint64_t)source_width * mode->vtotal;
	r = multiply(&fetch, refresh);
	if (!r)
		r = multiply(&fetch, bytes);
	if (r)
		return r;
	if (source_height > destination_height) {
		r = multiply(&fetch, source_height);
		if (r)
			return r;
		fetch = divide_up(fetch, destination_height);
	}
	back_sync = mode->vtotal - mode->vsync_start;
	blank = mode->vtotal - mode->vdisplay;
	available = back_sync > cfg->prefill_lines ? back_sync :
		    MIN(blank, cfg->prefill_lines);
	prefill = fetch;
	r = multiply(&prefill, cfg->prefill_lines);
	if (r)
		return r;
	prefill = divide_up(prefill, available);
	fetch = MAX(fetch, prefill);
	r = multiply(&fetch, cfg->bandwidth_margin);
	if (r)
		return r;
	out->bytes_per_second = divide_up(fetch, 100);
	return 0;
}
