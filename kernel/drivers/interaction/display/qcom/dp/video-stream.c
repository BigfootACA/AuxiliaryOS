/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

typedef struct qcom_dp_tu{
	uint8_t size_minus_one;
	uint8_t valid_boundary;
	uint8_t valid_lower_boundary;
	uint8_t upper_boundary_count;
	uint8_t lower_boundary_count;
	uint16_t delay_start;
	bool boundary_moderation;
}qcom_dp_tu;

static uint64_t dp_div_round_up(uint64_t numerator,uint64_t denominator){
	return numerator/denominator+!!(numerator%denominator);
}

static int dp_calc_tu(qcom_dp*dp,const display_timing*mode,qcom_dp_tu*result){
	uint64_t ratio_num=(uint64_t)mode->clock_khz*3U;
	uint64_t ratio_den=(uint64_t)dp->selected_rate_khz*dp->selected_lanes;
	uint64_t payload=(uint64_t)mode->hdisplay*3U;
	uint64_t best_error=UINT64_MAX;
	unsigned best_size=0;
	unsigned best_valid=0;
	if(unlikely(!ratio_num||!ratio_den||!payload))return EINVAL;
	for(unsigned size=32;size<=64;size++){
		uint64_t scaled=ratio_num*size;
		unsigned valid=(unsigned)dp_div_round_up(scaled,ratio_den);
		uint64_t error=(uint64_t)valid*ratio_den-scaled;
		if(!valid||valid>size)continue;
		if(error<best_error){
			best_error=error;
			best_size=size;
			best_valid=valid;
		}
	}
	if(!best_size)return ERANGE;
	uint64_t n_tus=payload/best_valid;
	uint64_t extra_bytes=dp_div_round_up((n_tus+1U)*best_error,ratio_den);
	uint64_t extra_pclk=dp_div_round_up(extra_bytes,3U);
	uint64_t extra_link=dp_div_round_up(extra_pclk*dp->selected_rate_khz,mode->clock_khz);
	uint64_t margin=dp_div_round_up(4U*(uint64_t)dp->selected_rate_khz,mode->clock_khz);
	uint64_t delay=extra_link+(best_size-best_valid)+margin;
	*result=(qcom_dp_tu){
		.size_minus_one=(uint8_t)(best_size-1U),
		.valid_boundary=(uint8_t)best_valid,
		.delay_start=(uint16_t)MIN(delay,(uint64_t)UINT16_MAX),
	};
	if(best_error){
		uint64_t best_num=best_error;
		uint64_t best_den=1U;
		uint64_t hblank=mode->htotal-mode->hdisplay;
		bool best_even=false;
		bool legacy_even=!(n_tus%dp->selected_lanes);
		qcom_dp_tu moderated={0};
		for(unsigned extra_cycles=4;extra_cycles;extra_cycles--){
			uint64_t buffer_margin=dp_div_round_up(extra_cycles*(uint64_t)dp->selected_rate_khz,mode->clock_khz);
			for(unsigned size=32;size<=64;size++){
				uint64_t scaled=ratio_num*size;
				unsigned upper=(unsigned)dp_div_round_up(scaled,ratio_den);
				if(upper<=1U||upper>size)continue;
				for(unsigned up_count=1;up_count<=15;up_count++)for(unsigned low_count=1;low_count<=15;low_count++){
					uint64_t count=up_count+low_count;
					uint64_t average=up_count*upper+low_count*(upper-1U);
					uint64_t required=scaled*count;
					uint64_t supplied=average*ratio_den;
					if(supplied<required)continue;
					uint64_t error=supplied-required;
					if(error>=best_error*count)continue;
					uint64_t candidate_tus=payload*count/average;
					bool even=!(candidate_tus%dp->selected_lanes);
					if(legacy_even&&!even)continue;
					if(best_even&&!even)continue;
					uint64_t incl=dp_div_round_up(payload*count,average);
					uint64_t extra1=dp_div_round_up(incl*error,count*ratio_den);
					uint64_t upper_error=(uint64_t)upper*ratio_den-scaled;
					uint64_t extra2=dp_div_round_up(up_count*dp->selected_lanes*upper_error,ratio_den);
					uint64_t pclk=dp_div_round_up(extra1+extra2,3U);
					uint64_t link=dp_div_round_up(pclk*dp->selected_rate_khz,mode->clock_khz);
					uint64_t candidate_delay=link+(size-upper+1U)+buffer_margin;
					if(
						candidate_delay>1023U||hblank<=4U||(hblank-4U)*(uint64_t)dp->selected_rate_khz<candidate_delay*mode->clock_khz||
						(uint64_t)mode->hdisplay*dp->selected_rate_khz<candidate_delay*mode->clock_khz
					)continue;
					if(!best_even&&even){
						best_even=true;
						best_num=best_error;
						best_den=1U;
						moderated=(qcom_dp_tu){0};
					}
					if(error*best_den>best_num*count)continue;
					if(error*best_den==best_num*count&&moderated.boundary_moderation&&candidate_delay>=moderated.delay_start)continue;
					best_num=error;
					best_den=count;
					moderated=(qcom_dp_tu){
						.size_minus_one=(uint8_t)(size-1U),
						.valid_boundary=(uint8_t)upper,
						.valid_lower_boundary=(uint8_t)(upper-1U),
						.upper_boundary_count=(uint8_t)up_count,
						.lower_boundary_count=(uint8_t)low_count,
						.delay_start=(uint16_t)candidate_delay,
						.boundary_moderation=true,
					};
				}
			}
		}
		if(moderated.boundary_moderation)*result=moderated;
	}
	return result->delay_start<=1023U?0:ERANGE;
}

static const struct qcom_dp_stream_layout stream_layouts[QCOM_DP_MAX_STREAMS] = {
	{
		.configuration = REG_DP_CONFIGURATION_CTRL,
		.mvid = REG_DP_SOFTWARE_MVID,
		.nvid = REG_DP_SOFTWARE_NVID,
		.total = REG_DP_TOTAL_HOR_VER,
		.start = REG_DP_START_HOR_VER_FROM_SYNC,
		.width = REG_DP_HSYNC_VSYNC_WIDTH_POLARITY,
		.active = REG_DP_ACTIVE_HOR_VER,
		.misc = REG_DP_MISC1_MISC0,
		.compression = REG_DP_COMPRESSION_MODE_CTRL,
		.slots_low = REG_DP_MST_SLOTS_LOW,
		.slots_high = REG_DP_MST_SLOTS_HIGH,
		.rate_governor = REG_DP_MST_RATE_GOVERNOR,
		.vcpf_push = DP_STATE_MST0_PUSH_VCPF,
		.vcpf_sent = DP_INTR_MST0_VCPF_SENT,
		.clock_phase = QCOM_DP_CLOCK_STREAM0,
	},
	{
		.configuration = REG_DP1_CONFIGURATION_CTRL,
		.mvid = REG_DP1_SOFTWARE_MVID,
		.nvid = REG_DP1_SOFTWARE_NVID,
		.total = REG_DP1_TOTAL_HOR_VER,
		.start = REG_DP1_START_HOR_VER_FROM_SYNC,
		.width = REG_DP1_HSYNC_VSYNC_WIDTH_POLARITY,
		.active = REG_DP1_ACTIVE_HOR_VER,
		.misc = REG_DP1_MISC1_MISC0,
		.compression = REG_DP1_COMPRESSION_MODE_CTRL,
		.slots_low = REG_DP_MST_STREAM1_SLOTS_LOW,
		.slots_high = REG_DP_MST_STREAM1_SLOTS_HIGH,
		.rate_governor = REG_DP_MST_STREAM1_RATE_GOVERNOR,
		.vcpf_push = DP_STATE_MST1_PUSH_VCPF,
		.vcpf_sent = DP_INTR_MST1_VCPF_SENT,
		.clock_phase = QCOM_DP_CLOCK_STREAM1,
	},
};

const struct qcom_dp_stream_layout *qcom_dp_stream_layout(unsigned int index)
{
	return index < QCOM_DP_MAX_STREAMS ? &stream_layouts[index] : NULL;
}

void qcom_dp_stream_timing(qcom_dp *dp, unsigned int index, const display_timing *mode)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	uint32_t total, start, width, active, mvid;
	uint32_t nvid = 32768;
	uint64_t mvid64;

	total = (mode->vtotal << 16) | mode->htotal;
	start = ((mode->vtotal - mode->vsync_start) << 16) |
		(mode->htotal - mode->hsync_start);
	width = ((mode->vsync_end - mode->vsync_start) << 16) |
		(mode->hsync_end - mode->hsync_start);
	active = (mode->vdisplay << 16) | mode->hdisplay;
	mvid64 = (uint64_t)mode->clock_khz * nvid;
	mvid = (uint32_t)((mvid64 + dp->selected_rate_khz / 2) / dp->selected_rate_khz);
	if(mode->flags&DISPLAY_TIMING_NHSYNC)width|=BIT(15);
	if(mode->flags&DISPLAY_TIMING_NVSYNC)width|=BIT(31);
	qcom_dp_link_write(dp, layout->total, total);
	qcom_dp_link_write(dp, layout->start, start);
	qcom_dp_link_write(dp, layout->width, width);
	qcom_dp_link_write(dp, layout->active, active);
	qcom_dp_link_write(dp, layout->mvid, mvid);
	qcom_dp_link_write(dp, layout->nvid, nvid);
	qcom_dp_link_write(dp, layout->misc, DP_MISC0_SYNCHRONOUS_CLK | DP_MISC0_BPC_8);
	qcom_dp_link_write(dp, layout->compression, 0);
}

int qcom_dp_program_stream(qcom_dp *dp, const display_timing *mode)
{
	const uint32_t phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
				BIT(QCOM_DP_CLOCK_STREAM0);
	uint32_t intf;
	qcom_dp_tu tu;
	int r;

	if (!dp || !mode || !dp->variant || !dp->selected_rate_khz || !dp->selected_lanes)
		return EINVAL;
	if ((dp->clock_phases & phases) != phases)
		return EAGAIN;
	r = dp_calc_tu(dp, mode, &tu);
	if (r)
		return r;
	qcom_dp_source_link_config(dp);
	intf = qcom_dp_region_read(&dp->p0, MMSS_DP_INTF_CONFIG);
	if (qcom_dp_pixels_per_clock(dp) == 2)
		intf |= DP_INTF_CONFIG_DATABUS_WIDEN;
	else
		intf &= ~DP_INTF_CONFIG_DATABUS_WIDEN;
	qcom_dp_region_write(&dp->p0, MMSS_DP_INTF_CONFIG, intf);
	qcom_dp_mst_stream_config(dp, true);
	qcom_dp_stream_timing(dp, 0, mode);
	qcom_dp_region_write(&dp->p0, MMSS_DP_DSC_DTO_COUNT, 0);
	qcom_dp_region_write(&dp->p0, MMSS_DP_DSC_DTO, 0);
	qcom_dp_link_write(dp,REG_DP_VALID_BOUNDARY,tu.valid_boundary|((uint32_t)tu.delay_start<<16));
	qcom_dp_link_write(dp,REG_DP_TU,tu.size_minus_one);
	qcom_dp_link_write(
		dp,
		REG_DP_VALID_BOUNDARY_2,
		((uint32_t)tu.valid_lower_boundary<<1)|((uint32_t)tu.upper_boundary_count<<16)|
		((uint32_t)tu.lower_boundary_count<<20)|(tu.boundary_moderation?BIT(0):0)
	);
	if (dp->mst_only)
		return qcom_dp_mst_source(dp, mode);
	return 0;
}

static int dp_encoder_mode_valid(display_encoder*encoder,const display_timing*mode){
	qcom_dp*dp=encoder?encoder->private:NULL;
	return qcom_dp_mode_valid(dp,mode);
}

static int dp_encoder_enable(display_encoder*encoder,const display_timing*mode){
	qcom_dp*dp=encoder?encoder->private:NULL;
	return qcom_dp_mode_valid(dp,mode);
}

static void dp_encoder_disable(display_encoder*encoder){
	(void)encoder;
}

const display_encoder_ops qcom_dp_encoder_ops={
	.mode_valid=dp_encoder_mode_valid,
	.atomic_enable=dp_encoder_enable,
	.atomic_disable=dp_encoder_disable,
};
