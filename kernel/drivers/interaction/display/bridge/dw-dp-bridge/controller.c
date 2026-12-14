/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "dw-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display-edid.h>
#include"dw-dp-internal.h"

static int dp_configure_link(display_dp_aux*aux,uint32_t rate_khz,unsigned lanes,bool enhanced){
	dw_dp*dp=aux?aux->private:NULL;
	phy_configure_opts_dp options;
	uint32_t control;
	uint8_t power=DP_SET_POWER_D0;
	bool invalid;
	int r;
	invalid=!dp||!dp->phy_powered||!rate_khz||rate_khz>dp->data.max_link_rate_khz||!lanes||lanes>dp->data.max_lanes;
	if(unlikely(invalid))return EINVAL;
	dp->selected_rate_khz=rate_khz;
	dp->selected_lanes=lanes;
	memzero(&options,sizeof(options));
	options.link_rate=rate_khz/100U;
	options.lanes=lanes;
	options.ssc=dp->link.downspread_supported;
	options.set_rate=true;
	options.set_lanes=true;
	control=dp_read(dp,DW_DP_PHYIF_CTRL);
	control=(control&~DP_PHY_POWER_MASK)|(3U<<DP_PHY_POWER_SHIFT);
	dp_write(dp,DW_DP_PHYIF_CTRL,control);
	if((r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
	control&=~(DP_PHY_POWER_MASK|DP_PHY_LANES_MASK|DP_PHY_XMIT_MASK|DP_PHY_SSC_DISABLE);
	control|=(lanes/2U)<<DP_PHY_LANES_SHIFT|((uint32_t)BITMASK(lanes)<<DP_PHY_XMIT_SHIFT);
	if(!options.ssc)control|=DP_PHY_SSC_DISABLE;
	dp_write(dp,DW_DP_PHYIF_CTRL,control);
	dp_mod(dp,DW_DP_CCTL,DP_ENHANCED_FRAMING,enhanced?DP_ENHANCED_FRAMING:0);
	(void)display_dp_dpcd_write(&dp->aux,DP_DPCD_SET_POWER,&power,1);
	if((r=dp_sink_configure(dp,enhanced))!=0)return r;
	if((r=dp_train_link(dp))!=0)return r;
	dp->trained=true;
	return 0;
}

static int dp_enable_stream(display_dp_aux*aux,const display_timing*mode){
	dw_dp*dp=aux?aux->private:NULL;
	uint32_t hblank,vblank,hsync,hfront,vsync,vfront,polarity=0;
	uint64_t tu10;
	uint32_t average,frac,threshold,hblank_interval;
	if(unlikely(!dp||!mode||!dp->trained||!dp->selected_rate_khz||!dp->selected_lanes))return EINVAL;
	hblank=mode->htotal-mode->hdisplay;
	vblank=mode->vtotal-mode->vdisplay;
	hsync=mode->hsync_end-mode->hsync_start;
	hfront=mode->hsync_start-mode->hdisplay;
	vsync=mode->vsync_end-mode->vsync_start;
	vfront=mode->vsync_start-mode->vdisplay;
	dp_mod(
		dp,DW_DP_VSAMPLE_CTRL,
		DP_PIXEL_MODE_MASK|DP_VIDEO_MAPPING_MASK|DP_VIDEO_STREAM_ENABLE,
		(uint32_t)dp->data.pixel_mode<<DP_PIXEL_MODE_SHIFT|DP_RGB_8BIT_MAPPING<<DP_VIDEO_MAPPING_SHIFT
	);
	if(mode->flags&DISPLAY_TIMING_PHSYNC)polarity|=DP_HSYNC_POSITIVE;
	if(mode->flags&DISPLAY_TIMING_PVSYNC)polarity|=DP_VSYNC_POSITIVE;
	dp_write(dp,DW_DP_VINPUT_POLARITY_CTRL,polarity);
	dp_write(dp,DW_DP_VIDEO_CONFIG1,mode->hdisplay<<16|(hblank&0x3fffU)<<2|((mode->flags&DISPLAY_TIMING_INTERLACE)?BIT(1):0));
	dp_write(dp,DW_DP_VIDEO_CONFIG2,vblank<<16|mode->vdisplay);
	dp_write(dp,DW_DP_VIDEO_CONFIG3,hsync<<16|hfront);
	dp_write(dp,DW_DP_VIDEO_CONFIG4,vsync<<16|vfront);
	dp_write(dp,DW_DP_VIDEO_MSA1,(mode->vtotal-mode->vsync_start)<<16|(mode->htotal-mode->hsync_start));
	dp_write(dp,DW_DP_VIDEO_MSA2,DP_MSA_8_BPC<<24);
	dp_write(dp,DW_DP_VIDEO_MSA3,0);
	tu10=(uint64_t)mode->clock_khz*24U*64U*10U/((uint64_t)dp->selected_rate_khz*dp->selected_lanes*8U);
	average=(uint32_t)(tu10/10U);
	frac=(uint32_t)(tu10%10U);
	if(average>0x7fU)return ERANGE;
	threshold=average<6U?32U:16U;
	dp_write(dp,DW_DP_VIDEO_CONFIG5,((threshold>>6U)&3U)<<21|(frac&0xfU)<<16|(threshold&0x7fU)<<7|average);
	hblank_interval=(uint32_t)((uint64_t)hblank*(dp->selected_rate_khz/4U)/mode->clock_khz);
	dp_write(dp,DW_DP_VIDEO_HBLANK_INTERVAL,BIT(16)|(hblank_interval&0xffffU));
	dp_mod(dp,DW_DP_VSAMPLE_CTRL,DP_VIDEO_STREAM_ENABLE,DP_VIDEO_STREAM_ENABLE);
	return 0;
}

static void dp_disable_stream(display_dp_aux*aux){
	dw_dp*dp=aux?aux->private:NULL;
	uint8_t power=DP_SET_POWER_D3;
	if(!dp)return;
	dp_mod(dp,DW_DP_VSAMPLE_CTRL,DP_VIDEO_STREAM_ENABLE,0);
	dp_mod(dp,DW_DP_PHYIF_CTRL,DP_PHY_XMIT_MASK|DP_PHY_POWER_MASK,3U<<DP_PHY_POWER_SHIFT);
	if(dp->phy_powered)
		(void)display_dp_dpcd_write(&dp->aux,DP_DPCD_SET_POWER,&power,1);
	dp->trained=false;
}

const display_dp_aux_ops dw_dp_aux_ops={
	.transfer=dp_aux_transfer,
	.configure_link=dp_configure_link,
	.enable_stream=dp_enable_stream,
	.disable_stream=dp_disable_stream,
};

static int dp_edid_read_block(dw_dp*dp,unsigned block,uint8_t data[128]){
	uint8_t segment=(uint8_t)(block/2U),offset=(uint8_t)((block&1U)*128U);
	int r;
	if(block>=2U){
		r=display_dp_aux_transfer(&dp->aux,DISPLAY_DP_AUX_I2C_WRITE|DP_AUX_I2C_MOT,0x30,&segment,1);
		if(r!=1)return r<0?-r:EIO;
	}
	r=display_dp_aux_transfer(&dp->aux,DISPLAY_DP_AUX_I2C_WRITE|DP_AUX_I2C_MOT,0x50,&offset,1);
	if(r!=1)return r<0?-r:EIO;
	for(unsigned at=0;at<128U;at+=16U){
		uint8_t request=DISPLAY_DP_AUX_I2C_READ;
		if(at+16U<128U)request|=DP_AUX_I2C_MOT;
		r=display_dp_aux_transfer(&dp->aux,request,0x50,&data[at],16);
		if(r!=16)return r<0?-r:EIO;
	}
	return 0;
}

static int dp_probe_sink(dw_dp*dp){
	int r=display_dp_link_probe(&dp->aux,&dp->link);
	if(r)return r;
	dp->link.max_rate_khz=MIN(dp->link.max_rate_khz,dp->data.max_link_rate_khz);
	dp->link.max_lanes=MIN(dp->link.max_lanes,dp->data.max_lanes);
	if(!dp->link.max_rate_khz||!dp->link.max_lanes)return ENOTSUP;
	dp->link_probed=true;
	return 0;
}

static int dp_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	dw_dp*dp=connector?connector->private:NULL;
	uint8_t data[128];
	size_t count=0;
	int r;
	if(unlikely(!dp||!modes||!capacity))return EINVAL;
	if((r=dp_power_on(dp))!=0)return r;
	if(!dp->link_probed&&(r=dp_probe_sink(dp))!=0)goto out;
	if((r=dp_edid_read_block(dp,0,data))!=0)goto out;
	if(connector&&display_edid_is_television(data))connector->tv_sink=true;
	r=display_edid_append_timings(data,true,modes,capacity,&count);
	if(r&&r!=ENOSPC){r=0;goto out;}
	for(
		unsigned block=1,extensions=MIN((unsigned)data[126],8U);
		block<=extensions;block++
	){
		if(dp_edid_read_block(dp,block,data)!=0)continue;
		if(connector&&display_edid_is_television(data))connector->tv_sink=true;
		(void)display_edid_append_timings(data,false,modes,capacity,&count);
	}
	for(size_t i=0;i<count;i++)modes[i].id=(uint32_t)i;
	r=(int)count;
out:
	dp_power_off(dp);
	return r;
}

static display_connector_status dp_detect(display_connector*connector){
	dw_dp*dp=connector?connector->private:NULL;
	if(!dp)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	return ((dp_read(dp,DW_DP_HPD_STATUS)&DP_HPD_STATE_MASK)>>
		DP_HPD_STATE_SHIFT)==DP_HPD_STATE_PLUG?
		DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
}

static bool dp_mode_fits(const display_timing*mode,uint32_t rate,unsigned lanes){
	return (uint64_t)mode->clock_khz*24U<=(uint64_t)rate*lanes*8U;
}

static int dp_mode_valid_common(dw_dp*dp,const display_timing*mode){
	static const uint32_t rates[]={162000U,270000U,540000U,810000U};
	bool invalid;
	invalid=!dp||!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||
		mode->hdisplay>mode->hsync_start||mode->hsync_start>mode->hsync_end||mode->hsync_end>mode->htotal||
		mode->vdisplay>mode->vsync_start||mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal;
	if(unlikely(invalid))return EINVAL;
	for(unsigned lanes=1U;lanes<=dp->data.max_lanes;lanes<<=1U)
		for(size_t i=0;i<ARRAY_SIZE(rates);i++)
			if(
				rates[i]<=dp->data.max_link_rate_khz&&
				(!dp->link_probed||(rates[i]<=dp->link.max_rate_khz&&lanes<=dp->link.max_lanes))&&dp_mode_fits(mode,rates[i],lanes)
			){
				if(dp->data.output_ops&&dp->data.output_ops->mode_valid)
					return dp->data.output_ops->mode_valid(dp->data.private,mode);
				return 0;
			}
	return ERANGE;
}

static int dp_connector_mode_valid(display_connector*connector,const display_timing*mode){
	return dp_mode_valid_common(connector?connector->private:NULL,mode);
}

static int dp_encoder_mode_valid(display_encoder*encoder,const display_timing*mode){
	return dp_mode_valid_common(encoder?encoder->private:NULL,mode);
}

static int dp_bridge_mode_valid(display_bridge*bridge,const display_timing*mode){
	return dp_mode_valid_common(bridge?bridge->private:NULL,mode);
}

static int dp_select_link(dw_dp*dp,const display_timing*mode){
	static const uint32_t rates[]={810000U,540000U,270000U,162000U};
	for(
		unsigned lanes=MIN(dp->data.max_lanes,dp->link.max_lanes);lanes;
		lanes>>=1U
	)for(size_t i=0;i<ARRAY_SIZE(rates);i++){
		uint32_t rate=rates[i];
		if(rate>dp->data.max_link_rate_khz||rate>dp->link.max_rate_khz||!dp_mode_fits(mode,rate,lanes))continue;
		if(dp->link.use_rate_table){
			bool found=false;
			for(unsigned j=0;j<dp->link.supported_rate_count;j++)if(
				dp->link.supported_rates_khz[j]==rate
			){
				found=true;
				break;
			}
			if(!found)continue;
		}
		dp->selected_rate_khz=rate;
		dp->selected_lanes=lanes;
		return 0;
	}
	return ERANGE;
}

static int dp_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	dw_dp*dp=bridge?bridge->private:NULL;
	int r;
	if(unlikely(!dp||!mode))return EINVAL;
	if((r=dp_power_on(dp))!=0)return r;
	if(!dp->link_probed&&(r=dp_probe_sink(dp))!=0)goto fail;
	if((r=dp_select_link(dp,mode))!=0)goto fail;
	if((r=display_dp_link_configure(&dp->aux,&dp->link,dp->selected_rate_khz,dp->selected_lanes))!=0)goto fail;
	return 0;
fail:
	dp_power_off(dp);
	return r;
}

static int dp_bridge_enable(display_bridge*bridge,const display_timing*mode){
	dw_dp*dp=bridge?bridge->private:NULL;
	if(dp)
		return display_dp_stream_enable(&dp->aux,&dp->link,mode);
	return EINVAL;
}

static void dp_bridge_disable(display_bridge*bridge){
	dw_dp*dp=bridge?bridge->private:NULL;
	if(!dp)return;
	display_dp_stream_disable(&dp->aux,&dp->link);
}

static void dp_bridge_post_disable(display_bridge*bridge){
	dw_dp*dp=bridge?bridge->private:NULL;
	if(!dp)return;
	dp_power_off(dp);
}

static int dp_encoder_enable(display_encoder*encoder,const display_timing*mode){
	dw_dp*dp=encoder?encoder->private:NULL;
	if(unlikely(!dp))return EINVAL;
	if(dp->data.output_ops&&dp->data.output_ops->enable)
		return dp->data.output_ops->enable(dp->data.private,mode);
	return 0;
}

static void dp_encoder_disable(display_encoder*encoder){
	dw_dp*dp=encoder?encoder->private:NULL;
	if(dp&&dp->data.output_ops&&dp->data.output_ops->disable)
		dp->data.output_ops->disable(dp->data.private);
}

const display_encoder_ops dw_dp_encoder_ops={
	.mode_valid=dp_encoder_mode_valid,
	.atomic_enable=dp_encoder_enable,
	.atomic_disable=dp_encoder_disable,
};

const display_bridge_ops dw_dp_bridge_ops={
	.mode_valid=dp_bridge_mode_valid,
	.atomic_pre_enable=dp_bridge_pre_enable,
	.atomic_enable=dp_bridge_enable,
	.atomic_disable=dp_bridge_disable,
	.atomic_post_disable=dp_bridge_post_disable,
};

const display_connector_ops dw_dp_connector_ops={
	.detect=dp_detect,
	.get_modes=dp_get_modes,
	.mode_valid=dp_connector_mode_valid,
};
