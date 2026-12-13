/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM DSI packet formats and link-rate calculation. */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<limits.h>

bool dsi_type_is_long(uint8_t type,size_t tx_len){
	switch(type){
	case MIPI_DSI_NULL_PACKET:
	case MIPI_DSI_BLANKING_PACKET:
	case MIPI_DSI_GENERIC_LONG_WRITE:
	case MIPI_DSI_DCS_LONG_WRITE:return true;
	default:return tx_len>2;
	}
}

unsigned dsi_format_bpp(uint32_t format){
	switch(format){
	case 0:return 24;
	case 1:return 24;
	case 2:return 18;
	case 3:return 16;
	case 4:return 30;
	default:return 0;
	}
}

unsigned dsi_video_format(uint32_t format){
	switch(format){
	case 0:return 3;
	case 1:return 2;
	case 2:return 1;
	case 3:return 0;
	case 4:return 4;
	default:return 3;
	}
}

unsigned dsi_command_format(uint32_t format){
	switch(format){
	case 0:return 8;
	case 1:
	case 2:return 7;
	case 3:return 6;
	case 4:return 9;
	default:return 8;
	}
}

bool dsi_panel_rate_link(const qcom_dsi *d)
{
	return d->downstream && !d->downstream_transfer_time_us && d->downstream_clockrate;
}

bool dsi_wide_bus_enabled(const qcom_dsi *d)
{
	return d && d->dsc && d->is_6g && d->hw_version >= DSI_6G_VERSION_2_5;
}

static int dsi_calculate_command_rates(qcom_dsi *host, const display_timing *mode)
{
	uint64_t line, minimum, lane, frame, value, pixel_rate, src_rate, byte_rate;
	/*
	 * A panel-rate link keeps its bpp on the wire (CMD_CFG0 follows it), so
	 * the pixel clock is lane rate * lanes / bpp, as Android sets it (1.384
	 * Gbps x 4 / 30 = 184.5 MHz on a 10-bpc DSC panel); a transfer-time
	 * panel keeps the vendor's 24bpp ratio.
	 */
	unsigned int bpp = host->dsc && !dsi_panel_rate_link(host) ? 24U : dsi_format_bpp(host->format);
	unsigned int refresh = host->downstream_refresh_rate;

	if (!host->downstream_transfer_time_us && host->downstream_clockrate) {
		/*
		 * No transfer time: downstream drives the link at the panel's
		 * qcom,mdss-dsi-panel-clockrate, which its PHY timings are tuned
		 * for (1.384 Gbps gives Android's 173 MHz byte clock).
		 */
		lane = host->downstream_clockrate;
		goto rates;
	}
	if (!refresh || !mode->vdisplay || !mode->hdisplay || !host->lanes ||
	    !host->downstream_transfer_time_us)
		return EINVAL;
	frame = 1000000U / refresh;
	if (!frame || !host->downstream_transfer_time_us ||
	    host->downstream_transfer_time_us > frame)
		return ERANGE;
	if (host->dsc) {
		if (!host->dsc->bits_per_pixel)
			return EINVAL;
		if (__builtin_mul_overflow((uint64_t)host->dsc->slice_width,
					   host->dsc->bits_per_pixel, &value))
			return EOVERFLOW;
		line = value / 16U;
		if (__builtin_add_overflow(line, 56U, &line))
			return EOVERFLOW;
		if (__builtin_mul_overflow(line, host->dsc->slice_count, &value))
			return EOVERFLOW;
		if (value > UINT64_MAX / host->lanes)
			return EOVERFLOW;
		line = value / host->lanes;
	} else {
		if (__builtin_mul_overflow((uint64_t)(mode->hdisplay /
						     (host->bonded ? 2U : 1U)),
					   bpp, &value))
			return EOVERFLOW;
		line = value / host->lanes;
	}
	if (!line)
		return EINVAL;
	if (__builtin_mul_overflow(line, mode->vdisplay, &value))
		return EOVERFLOW;
	if (__builtin_mul_overflow(value, refresh, &minimum))
		return EOVERFLOW;
	if (__builtin_mul_overflow(minimum, frame, &value))
		return EOVERFLOW;
	lane = value / host->downstream_transfer_time_us;
	/*
	 * The panel's PHY timings are fixed for its declared lane rate; follow
	 * it when it also covers the transfer time, as the downstream driver.
	 */
	if (host->downstream_clockrate && host->downstream_clockrate >= lane)
		lane = host->downstream_clockrate;
rates:
	if (!host->lanes || !bpp)
		return EINVAL;
	if (__builtin_mul_overflow(lane, 15U, &value))
		return EOVERFLOW;
	if (lane > 5000000000ULL || value < 300000000ULL)
		return ERANGE;
	if (__builtin_add_overflow(lane, 4U, &value))
		return EOVERFLOW;
	if (__builtin_add_overflow(value / 8U, 1U, &byte_rate))
		return EOVERFLOW;
	byte_rate &= ~1ULL;
	if (__builtin_mul_overflow(byte_rate, 8U, &value))
		return EOVERFLOW;
	host->byte_rate = byte_rate;
	host->bit_rate = value;
	if (__builtin_mul_overflow(lane, host->lanes, &value))
		return EOVERFLOW;
	pixel_rate = value / bpp;
	if (__builtin_mul_overflow(pixel_rate, bpp, &value))
		return EOVERFLOW;
	src_rate = value / 8U;
	host->pixel_rate = pixel_rate;
	host->src_rate = src_rate;
	host->esc_rate = 19200000ULL;
	return 0;
}

int dsi_calculate_rates(qcom_dsi*d,const display_timing*mode){
	uint64_t pixel;
	uint64_t payload;
	uint64_t divisor;
	uint64_t multiplier;
	uint64_t bytes;
	uint64_t source_htotal;
	uint64_t wire_htotal;
	/* A video link is clocked for the format its engine sends, as downstream sizes it by dst_format. */
	uint32_t format=(d->mode_flags&MIPI_DSI_MODE_VIDEO)?dsi_video_link_format(d):d->format;
	unsigned bpp=dsi_format_bpp(format);
	if(unlikely(!mode||!bpp||!d->lanes))return EINVAL;
	if (d->downstream && !d->cphy && !(d->mode_flags & MIPI_DSI_MODE_VIDEO) &&
	    (d->downstream_transfer_time_us || d->downstream_clockrate))
		return dsi_calculate_command_rates(d, mode);
	if (__builtin_mul_overflow((uint64_t)mode->clock_khz, 1000U,
				   &pixel))
		return EOVERFLOW;
	if(d->bonded)pixel/=2U;
	if(d->dsc){
		if (__builtin_mul_overflow((uint64_t)d->dsc->slice_chunk_size,
					   d->dsc->slice_count, &bytes))
			return EOVERFLOW;
		uint64_t bits_per_clock;
		uint32_t divider=d->bonded?2U:1U;
		uint64_t active;
		/* Link clocks follow RGB payload depth, independent of the MDP bus. */
		if (__builtin_mul_overflow((uint64_t)d->dsc->bits_per_component,
					   3U, &bits_per_clock))
			return EOVERFLOW;
		if(unlikely(!bits_per_clock))return EINVAL;
		if (__builtin_mul_overflow(bytes, 8U, &wire_htotal) ||
		    __builtin_add_overflow(wire_htotal, bits_per_clock-1U,
					   &active))
			return EOVERFLOW;
		active/=bits_per_clock;
		source_htotal=mode->htotal/divider;
		if (unlikely(!source_htotal ||
			     source_htotal < mode->hdisplay/divider))
			return EINVAL;
		wire_htotal=source_htotal-mode->hdisplay/divider;
		if (__builtin_add_overflow(wire_htotal, active, &wire_htotal))
			return EOVERFLOW;
		if (__builtin_mul_overflow(pixel, wire_htotal, &pixel) ||
		    __builtin_add_overflow(pixel, source_htotal-1U, &pixel))
			return EOVERFLOW;
		pixel/=source_htotal;
	}
	if (__builtin_mul_overflow(pixel, bpp, &payload))
		return EOVERFLOW;
	if (__builtin_mul_overflow((uint64_t)(d->cphy?16U:8U), d->lanes,
				   &divisor))
		return EOVERFLOW;
	if (unlikely(!divisor))
		return EINVAL;
	multiplier=d->cphy?7U:8U;
	if (__builtin_add_overflow(payload, divisor-1U, &wire_htotal))
		return EOVERFLOW;
	d->byte_rate=wire_htotal/divisor;
	if (!d->byte_rate ||
	    __builtin_mul_overflow(d->byte_rate, multiplier, &d->bit_rate))
		return EOVERFLOW;
	/*
	 * As the downstream driver: a panel's qcom,mdss-dsi-panel-clockrate is
	 * the link rate its PHY timings are tuned for, and it drives the link at
	 * that rate whenever it covers what the timing needs.
	 */
	if (d->downstream && (d->mode_flags & MIPI_DSI_MODE_VIDEO) &&
	    d->downstream_clockrate >= d->bit_rate) {
		uint64_t timing_rate = d->bit_rate;

		/* The pixel and source clocks keep their ratio to the link rate. */
		if (__builtin_mul_overflow(pixel, (uint64_t)d->downstream_clockrate, &pixel) ||
		    __builtin_mul_overflow(payload, (uint64_t)d->downstream_clockrate, &payload))
			return EOVERFLOW;
		pixel /= timing_rate;
		payload /= timing_rate;
		d->bit_rate = d->downstream_clockrate;
		d->byte_rate = d->downstream_clockrate / multiplier;
	}
	if (__builtin_mul_overflow(d->bit_rate, 15U, &wire_htotal))
		return EOVERFLOW;
	if(d->bit_rate>5000000000ULL||wire_htotal<300000000ULL)return ERANGE;
	d->pixel_rate=pixel;
	d->src_rate = payload / 8U;
	d->esc_rate=19200000ULL;
	return 0;
}
