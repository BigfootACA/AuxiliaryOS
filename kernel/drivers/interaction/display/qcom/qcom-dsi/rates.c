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

bool dsi_wide_bus_enabled(const qcom_dsi *d)
{
	return d && d->dsc && d->is_6g && d->hw_version >= DSI_6G_VERSION_2_5;
}

int dsi_calculate_rates(qcom_dsi*d,const display_timing*mode){
	uint64_t pixel;
	uint64_t payload;
	uint64_t divisor;
	uint64_t multiplier;
	uint64_t source_htotal;
	uint64_t wire_htotal;
	unsigned bpp=dsi_format_bpp(d->format);
	if(unlikely(!mode||!bpp||!d->lanes))return EINVAL;
	pixel=(uint64_t)mode->clock_khz*1000U;
	if(d->bonded)pixel/=2U;
	if(d->dsc){
		uint64_t bytes=(uint64_t)d->dsc->slice_chunk_size*d->dsc->slice_count;
		unsigned bits_per_clock=d->dsc->bits_per_component*3U;
		uint32_t divider=d->bonded?2U:1U;
		uint64_t active;
		/* Link clocks follow RGB payload depth, independent of the MDP bus. */
		if(unlikely(!bits_per_clock))return EINVAL;
		active=(bytes*8U+bits_per_clock-1U)/bits_per_clock;
		source_htotal=mode->htotal/divider;
		if(unlikely(source_htotal<mode->hdisplay/divider))return EINVAL;
		wire_htotal=source_htotal-mode->hdisplay/divider+active;
		if(unlikely(pixel>UINT64_MAX/wire_htotal))return EOVERFLOW;
		pixel=(pixel*wire_htotal+source_htotal-1U)/source_htotal;
	}
	if(pixel>UINT64_MAX/bpp)return EOVERFLOW;
	payload=pixel*bpp;
	divisor=(d->cphy?16U:8U)*d->lanes;
	multiplier=d->cphy?7U:8U;
	d->byte_rate=(payload+divisor-1U)/divisor;
	if(!d->byte_rate||d->byte_rate>UINT64_MAX/multiplier)return EOVERFLOW;
	d->bit_rate=d->byte_rate*multiplier;
	if(d->bit_rate>5000000000ULL||d->bit_rate*15U<300000000ULL)return ERANGE;
	d->pixel_rate=pixel;
	d->esc_rate=19200000ULL;
	return 0;
}
