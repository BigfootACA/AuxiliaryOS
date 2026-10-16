// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dp"
#include "qcom-dp.h"
#include <kernel/core/cmdline.h>
#include <platform.h>

static uint32_t requested_width, requested_pattern, requested_mst_port;
static uint32_t requested_stream1_port;

REGISTER_CMDLINE(qcom_dp_mst_port) {
	.key = "qcom_dp_mst_port=",
	.type = cmd_cb_unsigned,
	.target.uint32 = &requested_mst_port,
	.val_len = sizeof(requested_mst_port),
	.max.uint32 = UINT32_MAX,
};

REGISTER_CMDLINE(qcom_dp_mst_stream1_port) {
	.key = "qcom_dp_mst_stream1_port=",
	.type = cmd_cb_unsigned,
	.target.uint32 = &requested_stream1_port,
	.val_len = sizeof(requested_stream1_port),
	.max.uint32 = UINT32_MAX,
};

REGISTER_CMDLINE(qcom_dp_pixels_per_clock) {
	.key = "qcom_dp_pixels_per_clock=",
	.type = cmd_cb_unsigned,
	.target.uint32 = &requested_width,
	.val_len = sizeof(requested_width),
	.max.uint32 = UINT32_MAX,
};

REGISTER_CMDLINE(qcom_dp_test_pattern) {
	.key = "qcom_dp_test_pattern=",
	.type = cmd_cb_unsigned,
	.target.uint32 = &requested_pattern,
	.val_len = sizeof(requested_pattern),
	.max.uint32 = UINT32_MAX,
};

unsigned int qcom_dp_pixels_per_clock(const qcom_dp *dp)
{
	return dp->pixels_per_clock ?: (dp->variant->wide_bus ? 2 : 1);
}

int qcom_dp_diagnostic_configure(qcom_dp *dp, unsigned int width, unsigned int pattern)
{
	if (!dp || !dp->variant || width > 2 || pattern > 1)
		return EINVAL;
	if (dp->dpu_bound || dp->streaming || dp->tpg_active ||
	    (dp->clock_phases & BIT(QCOM_DP_CLOCK_STREAM0)))
		return EBUSY;
	if (width == 2 && !dp->variant->wide_bus)
		return ENOTSUP;
	dp->pixels_per_clock = width ?: (pattern ? 1 : (dp->variant->wide_bus ? 2 : 1));
	dp->test_pattern = pattern;
	return 0;
}

int qcom_dp_diagnostic_probe(qcom_dp *dp)
{
	int r;

	if (!dp || requested_mst_port > 15 || (requested_mst_port && !dp->mst_only) ||
	    requested_stream1_port > 15 || (requested_stream1_port && !dp->mst_only))
		return EINVAL;
	r = qcom_dp_diagnostic_configure(dp, requested_width, requested_pattern);
	if (r)
		return r;
	dp->mst_preferred_port = requested_mst_port;
	dp->streams[0].requested_port = requested_stream1_port;
	for (unsigned int i = 0; i < QCOM_DP_MAX_STREAMS - 1; i++)
		dp->streams[i].test_pattern = dp->test_pattern;
	if (requested_stream1_port)
		dev_info(dp->dev, "MST stream 1 port requested: %u", requested_stream1_port);
	dp->diagnostics = requested_width || requested_pattern || requested_mst_port;
	if (requested_mst_port)
		dev_info(dp->dev, "MST terminal port requested: %u", requested_mst_port);

	if (requested_width || requested_pattern)
		dev_info(dp->dev, "DP diagnostic: %u pixel/clock, checker %s",
			 dp->pixels_per_clock, dp->test_pattern ? "enabled" : "disabled");
	return 0;
}

static const unsigned int tpg_registers[] = {
	MMSS_DP_BIST_ENABLE,
	MMSS_DP_INTF_HSYNC_CTL,
	MMSS_DP_INTF_VSYNC_PERIOD_F0,
	MMSS_DP_INTF_VSYNC_PERIOD_F1,
	MMSS_DP_INTF_VSYNC_PULSE_WIDTH_F0,
	MMSS_DP_INTF_VSYNC_PULSE_WIDTH_F1,
	MMSS_DP_INTF_DISPLAY_V_START_F0,
	MMSS_DP_INTF_DISPLAY_V_START_F1,
	MMSS_DP_INTF_DISPLAY_V_END_F0,
	MMSS_DP_INTF_DISPLAY_V_END_F1,
	MMSS_DP_INTF_ACTIVE_V_START_F0,
	MMSS_DP_INTF_ACTIVE_V_START_F1,
	MMSS_DP_INTF_ACTIVE_V_END_F0,
	MMSS_DP_INTF_ACTIVE_V_END_F1,
	MMSS_DP_INTF_DISPLAY_HCTL,
	MMSS_DP_INTF_ACTIVE_HCTL,
	MMSS_DP_INTF_POLARITY_CTL,
	MMSS_DP_TPG_MAIN_CONTROL,
	MMSS_DP_TPG_VIDEO_CONFIG,
};

static_assert(ARRAY_SIZE(tpg_registers) == DP_TPG_REGISTER_COUNT,
	      "TPG snapshot size mismatch");

static int tpg_access(qcom_dp *dp)
{
	uint32_t phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
			  BIT(QCOM_DP_CLOCK_STREAM0);

	if (!dp->phy_powered || (dp->clock_phases & phases) != phases)
		return EAGAIN;
	if (!dp->p0.base || dp->p0.length < MMSS_DP_TPG_VIDEO_CONFIG + sizeof(uint32_t))
		return ERANGE;
	return 0;
}

int qcom_dp_tpg_timing(const display_timing *mode, unsigned int width, uint32_t *values)
{
	uint32_t hstart, hend, hfront, htotal, vsync;
	uint64_t period;

	if (!mode || (mode->flags & DISPLAY_TIMING_INTERLACE) ||
	    !mode->clock_khz || !mode->hdisplay || !mode->vdisplay ||
	    mode->hdisplay > mode->hsync_start || mode->hsync_start > mode->hsync_end ||
	    mode->hsync_end > mode->htotal || mode->vdisplay > mode->vsync_start ||
	    mode->vsync_start > mode->vsync_end || mode->vsync_end > mode->vtotal)
		return EINVAL;
	if ((width != 1 && width != 2) || mode->hdisplay % width)
		return EINVAL;
	/* The wide TPG halves active pixels, retaining the full blanking interval. */
	htotal = mode->htotal - mode->hdisplay + mode->hdisplay / width;
	if (htotal > UINT16_MAX)
		return ERANGE;
	period = (uint64_t)mode->vtotal * htotal;
	if (period > UINT32_MAX)
		return EOVERFLOW;
	hfront = mode->hsync_start - mode->hdisplay;
	hstart = mode->htotal - mode->hsync_start;
	hend = htotal - hfront - 1;
	vsync = mode->vsync_end - mode->vsync_start;
	memset(values, 0, DP_TPG_REGISTER_COUNT * sizeof(*values));
	values[0] = 1;
	values[1] = (htotal << 16) | (mode->hsync_end - mode->hsync_start);
	values[2] = period;
	values[4] = vsync * htotal;
	values[6] = (mode->vtotal - mode->vsync_start) * htotal + hstart;
	values[8] = (mode->vtotal - (mode->vsync_start - mode->vdisplay)) *
		    htotal - 1 - hfront;
	values[14] = (hend << 16) | hstart;
	values[17] = DP_TPG_CHECKERED_RECT_PATTERN;
	values[18] = DP_TPG_VIDEO_RGB8;
	return 0;
}

void qcom_dp_tpg_program(qcom_dp_region *regs, const uint32_t *values)
{
	uint32_t timing;

	qcom_dp_tpg_disable(regs);
	for (unsigned int i = 1; i + 2 < ARRAY_SIZE(tpg_registers); i++)
		qcom_dp_region_write(regs, tpg_registers[i], values[i]);
	mem_barrier();
	qcom_dp_region_write(regs, MMSS_DP_TPG_MAIN_CONTROL, values[17]);
	qcom_dp_region_write(regs, MMSS_DP_TPG_VIDEO_CONFIG, values[18]);
	mem_barrier();
	qcom_dp_region_write(regs, MMSS_DP_BIST_ENABLE, 1);
	timing = qcom_dp_region_read(regs, MMSS_DP_TIMING_ENGINE_EN);
	qcom_dp_region_write(regs, MMSS_DP_TIMING_ENGINE_EN, timing | DP_TIMING_ENGINE_ENABLE);
	mem_barrier();
}

void qcom_dp_tpg_disable(qcom_dp_region *regs)
{
	uint32_t timing;

	qcom_dp_region_write(regs, MMSS_DP_TPG_MAIN_CONTROL, 0);
	qcom_dp_region_write(regs, MMSS_DP_BIST_ENABLE, 0);
	timing = qcom_dp_region_read(regs, MMSS_DP_TIMING_ENGINE_EN);
	qcom_dp_region_write(regs, MMSS_DP_TIMING_ENGINE_EN, timing & ~DP_TIMING_ENGINE_ENABLE);
	mem_barrier();
}

int qcom_dp_tpg_check(qcom_dp *dp, const display_timing *mode)
{
	uint32_t values[DP_TPG_REGISTER_COUNT];

	if (!dp)
		return EINVAL;
	if (!dp->test_pattern)
		return 0;
	if (!dp->p0.base || dp->p0.length < MMSS_DP_TPG_VIDEO_CONFIG + sizeof(uint32_t))
		return ERANGE;
	return qcom_dp_tpg_timing(mode, qcom_dp_pixels_per_clock(dp), values);
}

int qcom_dp_tpg_start(qcom_dp *dp, const display_timing *mode)
{
	uint32_t values[DP_TPG_REGISTER_COUNT], timing;
	int r;

	if (!dp)
		return EINVAL;
	if (!dp->test_pattern)
		return 0;
	r = tpg_access(dp);
	if (r)
		return r;
	r = qcom_dp_tpg_check(dp, mode);
	if (r)
		return r;
	if (!dp->trained || !dp->streaming)
		return EAGAIN;
	if (dp->tpg_active)
		return 0;
	r = qcom_dp_tpg_timing(mode, qcom_dp_pixels_per_clock(dp), values);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(tpg_registers); i++)
		dp->tpg_previous[i] = qcom_dp_region_read(&dp->p0, tpg_registers[i]);
	timing = qcom_dp_region_read(&dp->p0, MMSS_DP_TIMING_ENGINE_EN);
	dp->tpg_timing_previous = timing & DP_TIMING_ENGINE_ENABLE;
	dp->tpg_active = true;
	qcom_dp_tpg_program(&dp->p0, values);
	if (dp->dev)
		dev_info(dp->dev, "DP stream 0 checker: %ux%u, %u kHz, %u pixel/clock",
			 mode->hdisplay, mode->vdisplay, mode->clock_khz,
			 qcom_dp_pixels_per_clock(dp));
	return 0;
}

int qcom_dp_tpg_stop(qcom_dp *dp)
{
	uint32_t timing;
	int r;

	if (!dp)
		return EINVAL;
	if (!dp->tpg_active)
		return 0;
	r = tpg_access(dp);
	if (r)
		return r;
	qcom_dp_tpg_disable(&dp->p0);
	for (unsigned int i = 1; i + 2 < ARRAY_SIZE(tpg_registers); i++)
		qcom_dp_region_write(&dp->p0, tpg_registers[i], dp->tpg_previous[i]);
	qcom_dp_region_write(&dp->p0, MMSS_DP_TPG_MAIN_CONTROL, dp->tpg_previous[17]);
	qcom_dp_region_write(&dp->p0, MMSS_DP_TPG_VIDEO_CONFIG, dp->tpg_previous[18]);
	mem_barrier();
	qcom_dp_region_write(&dp->p0, MMSS_DP_BIST_ENABLE, dp->tpg_previous[0]);
	timing = qcom_dp_region_read(&dp->p0, MMSS_DP_TIMING_ENGINE_EN);
	qcom_dp_region_write(&dp->p0, MMSS_DP_TIMING_ENGINE_EN,
			     (timing & ~DP_TIMING_ENGINE_ENABLE) | dp->tpg_timing_previous);
	mem_barrier();
	dp->tpg_active = false;
	return 0;
}
