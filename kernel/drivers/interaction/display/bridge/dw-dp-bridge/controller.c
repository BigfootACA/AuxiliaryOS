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

#define DP_CEA(_vic,_clock,_ha,_hs,_he,_ht,_va,_vs,_ve,_vt,_flags) \
	{(_vic),{ \
		.clock_khz=(_clock), \
		.hdisplay=(_ha), \
		.hsync_start=(_hs), \
		.hsync_end=(_he), \
		.htotal=(_ht), \
		.vdisplay=(_va), \
		.vsync_start=(_vs), \
		.vsync_end=(_ve), \
		.vtotal=(_vt), \
		.flags=(_flags), \
	}}
static const dw_dp_cea_mode dp_cea_modes[]={
	DP_CEA(1,25175,640,656,752,800,480,490,492,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(2,27000,720,736,798,858,480,489,495,525,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(4,74250,1280,1390,1430,1650,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(16,148500,1920,2008,2052,2200,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(17,27000,720,732,796,864,576,581,586,625,DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC),
	DP_CEA(19,74250,1280,1720,1760,1980,720,725,730,750,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(31,148500,1920,2448,2492,2640,1080,1084,1089,1125,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(93,297000,3840,5116,5204,5500,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(95,297000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
	DP_CEA(97,594000,3840,4016,4104,4400,2160,2168,2178,2250,DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC),
};

static bool dp_edid_valid(const uint8_t data[128],bool base){
	static const uint8_t header[8]={0,0xff,0xff,0xff,0xff,0xff,0xff,0};
	unsigned sum=0;
	if(base&&memcmp(data,header,sizeof(header)))return false;
	for(unsigned i=0;i<128U;i++)sum+=data[i];
	return !(sum&0xffU);
}

static bool dp_timing_equal(const display_timing*a,const display_timing*b){
	return a->clock_khz==b->clock_khz&&a->hdisplay==b->hdisplay&&
		a->vdisplay==b->vdisplay&&a->htotal==b->htotal&&a->vtotal==b->vtotal;
}

static void dp_add_mode(display_timing*modes,size_t capacity,size_t*count,const display_timing*mode,bool preferred){
	if(!mode->clock_khz||!mode->hdisplay||!mode->vdisplay)return;
	for(size_t i=0;i<*count;i++)if(dp_timing_equal(&modes[i],mode)){
		if(preferred)modes[i].flags|=DISPLAY_TIMING_PREFERRED;
		return;
	}
	if(*count>=capacity)return;
	modes[*count]=*mode;
	if(preferred)modes[*count].flags|=DISPLAY_TIMING_PREFERRED;
	(*count)++;
}

static bool dp_parse_dtd(const uint8_t*dtd,display_timing*mode){
	uint32_t ha,hb,va,vb,ho,hw,vo,vw;
	if(!dtd[0]&&!dtd[1])return false;
	ha=dtd[2]|(uint32_t)(dtd[4]&0xf0U)<<4;
	hb=dtd[3]|(uint32_t)(dtd[4]&0x0fU)<<8;
	va=dtd[5]|(uint32_t)(dtd[7]&0xf0U)<<4;
	vb=dtd[6]|(uint32_t)(dtd[7]&0x0fU)<<8;
	ho=dtd[8]|(uint32_t)(dtd[11]&0xc0U)<<2;
	hw=dtd[9]|(uint32_t)(dtd[11]&0x30U)<<4;
	vo=(dtd[10]>>4)|(uint32_t)(dtd[11]&0x0cU)<<2;
	vw=(dtd[10]&0x0fU)|(uint32_t)(dtd[11]&3U)<<4;
	if(!ha||!hb||!va||!vb||!hw||!vw)return false;
	*mode=(display_timing){
		.clock_khz=(uint32_t)(dtd[0]|(uint16_t)dtd[1]<<8)*10U,
		.hdisplay=ha,
		.hsync_start=ha+ho,
		.hsync_end=ha+ho+hw,
		.htotal=ha+hb,
		.vdisplay=va,
		.vsync_start=va+vo,
		.vsync_end=va+vo+vw,
		.vtotal=va+vb,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC,
	};
	if((dtd[17]&0x18U)==0x18U){
		mode->flags=dtd[17]&BIT(1)?DISPLAY_TIMING_PHSYNC:DISPLAY_TIMING_NHSYNC;
		mode->flags|=dtd[17]&BIT(2)?DISPLAY_TIMING_PVSYNC:DISPLAY_TIMING_NVSYNC;
	}
	if(dtd[17]&BIT(7))mode->flags|=DISPLAY_TIMING_INTERLACE;
	return true;
}

static const dw_dp_cea_mode*dp_find_cea(unsigned vic){
	for(size_t i=0;i<ARRAY_SIZE(dp_cea_modes);i++)
		if(dp_cea_modes[i].vic==vic)return &dp_cea_modes[i];
	return NULL;
}

static void dp_parse_cta(const uint8_t data[128],display_timing*modes,size_t capacity,size_t*count){
	unsigned dtd=data[2]?:127U;
	if(data[0]!=2U||dtd<4U||dtd>127U)return;
	for(unsigned at=4U;at<dtd;){
		unsigned tag=data[at]>>5U,len=data[at]&0x1fU;
		if(at+1U+len>dtd)break;
		if(tag==2U)for(unsigned i=0;i<len;i++){
			uint8_t svd=data[at+1U+i];
			const dw_dp_cea_mode*cea=dp_find_cea(svd&0x7fU);
			if(cea)dp_add_mode(modes,capacity,count,&cea->timing,svd&BIT(7));
		}
		at+=1U+len;
	}
	for(unsigned at=dtd;at+18U<=127U;at+=18U){
		display_timing timing;
		if(dp_parse_dtd(&data[at],&timing))
			dp_add_mode(modes,capacity,count,&timing,false);
	}
}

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
	if((r=dp_edid_read_block(dp,0,data))!=0||!dp_edid_valid(data,true)){
		r=0;goto out;
	}
	for(unsigned at=54U,index=0;at+18U<=126U;at+=18U,index++){
		display_timing timing;
		if(dp_parse_dtd(&data[at],&timing))
			dp_add_mode(modes,capacity,&count,&timing,index==0);
	}
	for(
		unsigned block=1,extensions=MIN((unsigned)data[126],8U);
		block<=extensions;block++
	){
		if(dp_edid_read_block(dp,block,data)!=0||!dp_edid_valid(data,false))
			continue;
		dp_parse_cta(data,modes,capacity,&count);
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
