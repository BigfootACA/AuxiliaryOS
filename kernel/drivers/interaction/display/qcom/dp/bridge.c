/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

typedef struct qcom_dp_link_candidate{
	uint32_t rate;
	uint8_t lanes;
}qcom_dp_link_candidate;

static int dp_bridge_mode_valid(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	return qcom_dp_mode_valid(dp,mode);
}

static size_t dp_build_link_candidates(
	qcom_dp*dp,const display_timing*mode,qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES]
){
	static const unsigned lane_counts[]={1U,2U,4U};
	const uint32_t*rates=dp->sink.use_rate_table?dp->sink.supported_rates_khz:qcom_dp_standard_rates;
	size_t rate_count=dp->sink.use_rate_table?dp->sink.supported_rate_count:DP_STANDARD_RATE_COUNT;
	size_t count=0;
	for(size_t l=0;l<ARRAY_SIZE(lane_counts);l++)for(size_t r=0;r<rate_count;r++){
		bool duplicate=false;
		if(
			lane_counts[l]>dp->source_lanes||lane_counts[l]>dp->sink.max_lanes||
			!qcom_dp_sink_rate_supported(dp,rates[r])||!qcom_dp_mode_fits(mode->clock_khz,rates[r],lane_counts[l])
		)continue;
		for(size_t i=0;i<count;i++)if(candidates[i].rate==rates[r]&&candidates[i].lanes==lane_counts[l]){
			duplicate=true;
			break;
		}
		if(duplicate)continue;
		if(unlikely(count>=DP_MAX_LINK_CANDIDATES))return count;
		candidates[count++]=(qcom_dp_link_candidate){rates[r],(uint8_t)lane_counts[l]};
	}
	for(size_t i=1;i<count;i++){
		qcom_dp_link_candidate candidate=candidates[i];
		uint64_t bandwidth=(uint64_t)candidate.rate*candidate.lanes;
		size_t at=i;
		while(at){
			uint64_t previous=(uint64_t)candidates[at-1U].rate*candidates[at-1U].lanes;
			if(previous<bandwidth||(previous==bandwidth&&candidates[at-1U].rate<=candidate.rate))break;
			candidates[at]=candidates[at-1U];
			at--;
		}
		candidates[at]=candidate;
	}
	return count;
}

static int dp_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES];
	size_t candidate_count;
	int r=ERANGE;
	int last=ERANGE;
	if(unlikely(!dp||!mode))return EINVAL;
	if(!dp->variant->edp&&!dp->connected)return ENODEV;
	if(!dp->link_probed&&(r=qcom_dp_probe_sink(dp))!=0)return r;
	if((r=qcom_dp_mode_valid(dp,mode))!=0)return r;
	if(dp->sink.revision>=0x11U&&(r=qcom_dp_dpcd_write_byte(dp,DP_DPCD_SET_POWER,DP_SET_POWER_D0))!=0)return r;
	usleep(1000);
	candidate_count=dp_build_link_candidates(dp,mode,candidates);
	for(size_t i=0;i<candidate_count;i++){
		const qcom_dp_link_candidate*candidate=&candidates[i];
		if(
			candidate->lanes>dp->source_lanes||candidate->lanes>dp->sink.max_lanes||
			!qcom_dp_sink_rate_supported(dp,candidate->rate)||
			!qcom_dp_mode_fits(mode->clock_khz,candidate->rate,candidate->lanes)
		)continue;
		last=qcom_dp_try_link(dp,candidate->rate,candidate->lanes);
		if(!last)return 0;
	}
	return last;
}

static int dp_bridge_enable(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	uint64_t pixel_rate;
	int r;
	if(unlikely(!dp||!mode||!dp->trained||!dp->phy_powered))return EINVAL;
	pixel_rate=(uint64_t)mode->clock_khz*1000U;
	if(dp->variant->wide_bus)pixel_rate/=2U;
	if(dp->pixel_clock&&(r=clk_set_rate(dp->pixel_clock,pixel_rate))!=0)return r;
	if((r=qcom_dp_program_stream(dp,mode))!=0)return r;
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,DP_STATE_SEND_VIDEO);
	for(unsigned timeout=50000;timeout;timeout--){
		if(qcom_dp_link_read(dp,REG_DP_MAINLINK_READY)&DP_MAINLINK_READY_VIDEO){
			dp->streaming=true;
			dp->sink.stream_enabled=true;
			return 0;
		}
		usleep(10);
	}
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,DP_STATE_PUSH_IDLE);
	return ETIMEDOUT;
}

void qcom_dp_bridge_disable(display_bridge*bridge){
	qcom_dp*dp=bridge?bridge->private:NULL;
	if(!dp||!dp->streaming)return;
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,DP_STATE_PUSH_IDLE);
	for(unsigned timeout=3000;timeout;timeout--){
		uint32_t active=qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS2)&DP_INTR_IDLE_PATTERN_SENT;
		if(active){
			qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS,active);
			break;
		}
		usleep(10);
	}
	dp->streaming=false;
	dp->sink.stream_enabled=false;
}

void qcom_dp_bridge_post_disable(display_bridge*bridge){
	qcom_dp*dp=bridge?bridge->private:NULL;
	if(!dp)return;
	qcom_dp_mainlink_disable(dp);
	(void)qcom_dp_dpcd_write_byte(dp,DP_DPCD_SET_POWER,DP_SET_POWER_D3);
	if(dp->phy_powered){
		phy_power_off(dp->dp_phy);
		dp->phy_powered=false;
	}
	dp->trained=false;
	dp->sink.configured=false;
}

const display_bridge_ops qcom_dp_bridge_ops={
	.mode_valid=dp_bridge_mode_valid,
	.atomic_pre_enable=dp_bridge_pre_enable,
	.atomic_enable=dp_bridge_enable,
	.atomic_disable=qcom_dp_bridge_disable,
	.atomic_post_disable=qcom_dp_bridge_post_disable,
};
