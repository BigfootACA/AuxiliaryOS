/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "analogix-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include"analogix-dp-internal.h"

static int ax_configure_link(display_dp_aux*aux,uint32_t rate,unsigned lanes,bool enhanced){
	analogix_dp*dp=aux?aux->private:NULL;
	phy_configure_opts_dp options;
	uint8_t values[2],power=DP_POWER_D0;
	bool invalid;
	int r;
	invalid=!dp||!dp->phy_powered||!ax_rate_code(rate)||rate>dp->data.max_link_rate_khz||!lanes||lanes>dp->data.max_lanes;
	if(unlikely(invalid))return EINVAL;
	dp->selected_rate_khz=rate;
	dp->selected_lanes=lanes;
	memzero(&options,sizeof(options));
	options.link_rate=rate/100U;
	options.lanes=lanes;
	options.ssc=dp->data.ssc;
	options.set_rate=true;
	options.set_lanes=true;
	if(dp->data.dp_phy&&(r=phy_configure(dp->data.dp_phy,&options))!=0)return r;
	ax_write(dp,AX_LINK_BW_SET,ax_rate_code(rate));
	ax_write(dp,AX_LANE_COUNT_SET,lanes);
	ax_mod(dp,AX_SYS_CTL_4,AX_ENHANCED,enhanced?AX_ENHANCED:0);
	values[0]=ax_rate_code(rate);
	values[1]=(uint8_t)lanes|(enhanced?DP_ENHANCED_FRAME:0);
	(void)display_dp_dpcd_write(&dp->aux,DP_DPCD_SET_POWER,&power,1);
	if((r=display_dp_dpcd_write(&dp->aux,DP_DPCD_LINK_BW_SET,values,sizeof(values)))!=0)return r;
	values[0]=dp->data.ssc&&dp->link.downspread_supported?DP_SPREAD_AMP_0_5:0;
	values[1]=DP_ANSI_8B10B;
	if((r=display_dp_dpcd_write(&dp->aux,DP_DPCD_DOWNSPREAD_CTRL,values,sizeof(values)))!=0)return r;
	if((r=ax_train(dp))!=0)return r;
	dp->trained=true;
	return 0;
}

static void ax_write_split(analogix_dp*dp,unsigned low,unsigned high,uint32_t value,unsigned high_mask){
	ax_write(dp,low,value&0xffU);
	ax_write(dp,high,(value>>8)&high_mask);
}

static int ax_enable_stream(display_dp_aux*aux,const display_timing*mode){
	analogix_dp*dp=aux?aux->private:NULL;
	uint32_t hfront,hback,hsync,vfront,vback,vsync,flags=0;
	if(unlikely(!dp||!mode||!dp->trained))return EINVAL;
	hfront=mode->hsync_start-mode->hdisplay;
	hsync=mode->hsync_end-mode->hsync_start;
	hback=mode->htotal-mode->hsync_end;
	vfront=mode->vsync_start-mode->vdisplay;
	vsync=mode->vsync_end-mode->vsync_start;
	vback=mode->vtotal-mode->vsync_end;
	ax_write_split(dp,AX_TOTAL_LINE_L,AX_TOTAL_LINE_H,mode->vtotal,0xfU);
	ax_write_split(dp,AX_ACTIVE_LINE_L,AX_ACTIVE_LINE_H,mode->vdisplay,0xfU);
	ax_write(dp,AX_V_FRONT,vfront);
	ax_write(dp,AX_V_SYNC,vsync);
	ax_write(dp,AX_V_BACK,vback);
	ax_write_split(dp,AX_TOTAL_PIXEL_L,AX_TOTAL_PIXEL_H,mode->htotal,0x3fU);
	ax_write_split(dp,AX_ACTIVE_PIXEL_L,AX_ACTIVE_PIXEL_H,mode->hdisplay,0x3fU);
	ax_write_split(dp,AX_H_FRONT_L,AX_H_FRONT_H,hfront,0xfU);
	ax_write_split(dp,AX_H_SYNC_L,AX_H_SYNC_H,hsync,0xfU);
	ax_write_split(dp,AX_H_BACK_L,AX_H_BACK_H,hback,0xfU);
	if(mode->flags&DISPLAY_TIMING_INTERLACE)flags|=AX_INTERLACED;
	if(mode->flags&DISPLAY_TIMING_NVSYNC)flags|=AX_VSYNC_NEGATIVE;
	if(mode->flags&DISPLAY_TIMING_NHSYNC)flags|=AX_HSYNC_NEGATIVE;
	ax_write(dp,AX_VIDEO_CTL_2,AX_VIDEO_8_BPC);
	ax_write(dp,AX_VIDEO_CTL_10,flags);
	ax_mod(dp,AX_FUNC_EN_1,AX_RK_VID_CAP_DISABLE|AX_RK_VID_FIFO_DISABLE,0);
	ax_write(dp,AX_SOC_GENERAL_CTL,0x101);
	ax_mod(dp,AX_VIDEO_CTL_1,AX_VIDEO_ENABLE,AX_VIDEO_ENABLE);
	return 0;
}

static void ax_disable_stream(display_dp_aux*aux){
	analogix_dp*dp=aux?aux->private:NULL;
	uint8_t power=DP_POWER_D3;
	if(!dp)return;
	ax_mod(dp,AX_VIDEO_CTL_1,AX_VIDEO_ENABLE,0);
	if(dp->phy_powered)
		(void)display_dp_dpcd_write(&dp->aux,DP_DPCD_SET_POWER,&power,1);
	dp->trained=false;
}

static const display_dp_aux_ops ax_aux_ops={
	.transfer=ax_aux_transfer,
	.configure_link=ax_configure_link,
	.enable_stream=ax_enable_stream,
	.disable_stream=ax_disable_stream,
};

static bool ax_edid_valid(const uint8_t data[128]){
	static const uint8_t header[8]={0,0xff,0xff,0xff,0xff,0xff,0xff,0};
	unsigned sum=0;
	if(memcmp(data,header,sizeof(header)))return false;
	for(unsigned i=0;i<128;i++)sum+=data[i];
	return !(sum&0xffU);
}

static bool ax_parse_dtd(const uint8_t*dtd,display_timing*mode){
	uint32_t ha,hb,va,vb,ho,hw,vo,vw;
	if(!dtd[0]&&!dtd[1])return false;
	ha=dtd[2]|(uint32_t)(dtd[4]&0xf0U)<<4;
	hb=dtd[3]|(uint32_t)(dtd[4]&0x0fU)<<8;
	va=dtd[5]|(uint32_t)(dtd[7]&0xf0U)<<4;
	vb=dtd[6]|(uint32_t)(dtd[7]&0x0fU)<<8;
	ho=dtd[8]|(uint32_t)(dtd[11]&0xc0U)<<2;
	hw=dtd[9]|(uint32_t)(dtd[11]&0x30U)<<4;
	vo=(dtd[10]>>4)|(uint32_t)(dtd[11]&0x0cU)<<2;
	vw=(dtd[10]&0xfU)|(uint32_t)(dtd[11]&3U)<<4;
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

static int ax_edid_read(analogix_dp*dp,uint8_t data[128]){
	uint8_t offset=0;
	int r=display_dp_aux_transfer(&dp->aux,DISPLAY_DP_AUX_I2C_WRITE|DP_AUX_I2C_MOT,0x50,&offset,1);
	if(r!=1)return r<0?-r:EIO;
	for(unsigned at=0;at<128U;at+=16U){
		uint8_t request=DISPLAY_DP_AUX_I2C_READ;
		if(at+16U<128U)request|=DP_AUX_I2C_MOT;
		r=display_dp_aux_transfer(&dp->aux,request,0x50,&data[at],16);
		if(r!=16)return r<0?-r:EIO;
	}
	return 0;
}

static int ax_probe_sink(analogix_dp*dp){
	int r=display_dp_link_probe(&dp->aux,&dp->link);
	if(r)return r;
	dp->link.max_rate_khz=MIN(dp->link.max_rate_khz,dp->data.max_link_rate_khz);
	dp->link.max_lanes=MIN(dp->link.max_lanes,dp->data.max_lanes);
	if(!dp->link.max_rate_khz||!dp->link.max_lanes)return ENOTSUP;
	dp->link_probed=true;
	return 0;
}

static int ax_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	analogix_dp*dp=connector?connector->private:NULL;
	uint8_t edid[128];
	size_t count=0;
	int r;
	if(unlikely(!dp||!modes||!capacity))return EINVAL;
	if((r=ax_power_on(dp))!=0)return r;
	if(!dp->link_probed&&(r=ax_probe_sink(dp))!=0)goto out;
	if((r=ax_edid_read(dp,edid))!=0||!ax_edid_valid(edid)){
		r=0;
		goto out;
	}
	for(
		unsigned at=54U,index=0;at+18U<=126U&&count<capacity;
		at+=18U,index++
	)if(ax_parse_dtd(&edid[at],&modes[count])){
		modes[count].id=(uint32_t)count;
		if(index==0)modes[count].flags|=DISPLAY_TIMING_PREFERRED;
		count++;
	}
	r=(int)count;
out:
	ax_power_off(dp);
	return r;
}

static display_connector_status ax_detect(display_connector*connector){
	analogix_dp*dp=connector?connector->private:NULL;
	if(!dp)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	if(dp->data.force_hpd)return DISPLAY_CONNECTOR_STATUS_CONNECTED;
	return ax_read(dp,AX_SYS_CTL_3)&AX_HPD_STATUS?
		DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
}

static bool ax_mode_fits(const display_timing*mode,uint32_t rate,unsigned lanes){
	return (uint64_t)mode->clock_khz*24U<=(uint64_t)rate*lanes*8U;
}

static int ax_mode_valid_common(analogix_dp*dp,const display_timing*mode){
	static const uint32_t rates[]={162000U,270000U,540000U};
	if(unlikely(!dp||!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay))
		return EINVAL;
	for(unsigned lanes=1;lanes<=dp->data.max_lanes;lanes<<=1U)
		for(size_t i=0;i<ARRAY_SIZE(rates);i++)if(rates[i]<=dp->data.max_link_rate_khz&&ax_mode_fits(mode,rates[i],lanes)){
			if(dp->data.output_ops&&dp->data.output_ops->mode_valid)
				return dp->data.output_ops->mode_valid(dp->data.private,mode);
			return 0;
		}
	return ERANGE;
}

static int ax_connector_valid(display_connector*c,const display_timing*m){
	return ax_mode_valid_common(c?c->private:NULL,m);
}

static int ax_encoder_valid(display_encoder*e,const display_timing*m){
	return ax_mode_valid_common(e?e->private:NULL,m);
}

static int ax_bridge_valid(display_bridge*b,const display_timing*m){
	return ax_mode_valid_common(b?b->private:NULL,m);
}

static int ax_select_link(analogix_dp*dp,const display_timing*mode){
	static const uint32_t rates[]={540000U,270000U,162000U};
	for(
		unsigned lanes=MIN(dp->data.max_lanes,dp->link.max_lanes);lanes;
		lanes>>=1U
	)for(size_t i=0;i<ARRAY_SIZE(rates);i++)if(
		rates[i]<=dp->data.max_link_rate_khz&&rates[i]<=dp->link.max_rate_khz&&ax_mode_fits(mode,rates[i],lanes)
	){
		dp->selected_rate_khz=rates[i];
		dp->selected_lanes=lanes;
		return 0;
	}
	return ERANGE;
}

static int ax_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	analogix_dp*dp=bridge?bridge->private:NULL;
	int r;
	if(unlikely(!dp||!mode))return EINVAL;
	if((r=ax_power_on(dp))!=0)return r;
	if(!dp->link_probed&&(r=ax_probe_sink(dp))!=0)goto fail;
	if((r=ax_select_link(dp,mode))!=0)goto fail;
	if((r=display_dp_link_configure(&dp->aux,&dp->link,dp->selected_rate_khz,dp->selected_lanes))!=0)goto fail;
	return 0;
fail:
	ax_power_off(dp);
	return r;
}

static int ax_bridge_enable(display_bridge*bridge,const display_timing*mode){
	analogix_dp*dp=bridge?bridge->private:NULL;
	if(dp)
		return display_dp_stream_enable(&dp->aux,&dp->link,mode);
	return EINVAL;
}

static void ax_bridge_disable(display_bridge*bridge){
	analogix_dp*dp=bridge?bridge->private:NULL;
	if(dp)display_dp_stream_disable(&dp->aux,&dp->link);
}

static void ax_bridge_post_disable(display_bridge*bridge){
	analogix_dp*dp=bridge?bridge->private:NULL;
	if(dp)ax_power_off(dp);
}

static int ax_encoder_enable(display_encoder*encoder,const display_timing*mode){
	analogix_dp*dp=encoder?encoder->private:NULL;
	if(!dp)return EINVAL;
	if(dp->data.output_ops&&dp->data.output_ops->enable)
		return dp->data.output_ops->enable(dp->data.private,mode);
	return 0;
}

static void ax_encoder_disable(display_encoder*encoder){
	analogix_dp*dp=encoder?encoder->private:NULL;
	if(dp&&dp->data.output_ops&&dp->data.output_ops->disable)
		dp->data.output_ops->disable(dp->data.private);
}

static const display_connector_ops ax_connector_ops={
	.detect=ax_detect,
	.get_modes=ax_get_modes,
	.mode_valid=ax_connector_valid,
};

static const display_encoder_ops ax_encoder_ops={
	.mode_valid=ax_encoder_valid,
	.atomic_enable=ax_encoder_enable,
	.atomic_disable=ax_encoder_disable,
};

static const display_bridge_ops ax_bridge_ops={
	.mode_valid=ax_bridge_valid,
	.atomic_pre_enable=ax_bridge_pre_enable,
	.atomic_enable=ax_bridge_enable,
	.atomic_disable=ax_bridge_disable,
	.atomic_post_disable=ax_bridge_post_disable,
};

int analogix_dp_bind(
	analogix_dp**controller,display_output*output,device*dev,void*registers,size_t register_length,unsigned irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,const analogix_dp_plat_data*data
){
	analogix_dp*dp;
	const char*name;
	bool invalid;
	int r;
	if(controller)*controller=NULL;
	invalid=!controller||!output||!dev||dev->data!=output||!registers||register_length<=AX_SOC_GENERAL_CTL||
		!pipeline||!plane||!crtc||!data||!data->max_link_rate_khz||!data->max_lanes;
	if(unlikely(invalid))return EINVAL;
	if(unlikely(!(dp=zalloc(sizeof(*dp)))))return ENOMEM;
	dp->dev=dev;
	dp->base=registers;
	dp->register_length=register_length;
	dp->irq=irq;
	dp->data=*data;
	dp->output=output;
	dp->selected_rate_khz=data->max_link_rate_khz;
	dp->selected_lanes=data->max_lanes;
	mutex_init(&dp->aux_lock,"analogix-dp-aux");
	if(data->dp_phy){
		if((r=phy_init(data->dp_phy))!=0)goto fail;
		dp->phy_initialized=true;
		if((r=phy_set_mode(data->dp_phy,PHY_MODE_DP,data->edp?PHY_SUBMODE_EDP:PHY_SUBMODE_DP))!=0)goto fail;
	}
	ax_init_hw(dp);
	if((r=irq_register(irq,ax_irq,dp,"analogix-dp"))!=0)goto fail;
	dp->irq_registered=true;
	irq_enable(irq);
	dp->aux=(display_dp_aux){
		.dev=dev,
		.name="analogix-dp-aux",
		.ops=&ax_aux_ops,
		.private=dp,
	};
	if((r=display_dp_aux_register(&dp->aux))!=0)goto fail;
	dp->aux_registered=true;
	name=data->output_name?:(data->edp?"eDP-1":"DP-1");
	dp->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&ax_encoder_ops,
		.type=DISPLAY_ENCODER_DP,
		.private=dp,
	};
	if((r=display_encoder_register(pipeline,&dp->encoder))!=0)goto fail;
	dp->encoder_registered=true;
	dp->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(dp->encoder.index);
	dp->bridge=(display_bridge){
		.dev=dev,
		.name="analogix-dp",
		.ops=&ax_bridge_ops,
		.private=dp,
	};
	if((r=display_bridge_register(pipeline,&dp->bridge))!=0)goto fail;
	dp->bridge_registered=true;
	dp->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&ax_connector_ops,
		.type=data->edp?DISPLAY_CONNECTOR_EDP:DISPLAY_CONNECTOR_DISPLAYPORT,
		.bridge=&dp->bridge,
		.private=dp,
	};
	if((r=display_connector_register(pipeline,&dp->connector))!=0)goto fail;
	dp->connector_registered=true;
	if((r=display_output_init(output,dev,pipeline,plane,crtc,&dp->encoder,&dp->connector,NULL,0))!=0)goto fail;
	dp->output_initialized=true;
	*controller=dp;
	dev_info(dev,"Analogix %s core: %u lanes, %u kHz, IRQ %u",data->edp?"eDP":"DP",data->max_lanes,data->max_link_rate_khz,irq);
	return 0;
fail:
	/* display_output_init can populate output before reporting an error. */
	if(output->pipeline)(void)display_output_deinit(output);
	dp->output_initialized=false;
	if(dp->connector_registered)(void)display_connector_unregister(&dp->connector);
	if(dp->bridge_registered)(void)display_bridge_unregister(&dp->bridge);
	if(dp->encoder_registered)(void)display_encoder_unregister(&dp->encoder);
	if(dp->aux_registered)(void)display_dp_aux_unregister(&dp->aux);
	if(dp->irq_registered){
		irq_disable(irq);
		(void)irq_unregister_handler(irq,ax_irq,dp);
	}
	ax_power_off(dp);
	if(dp->phy_initialized)phy_exit(data->dp_phy);
	free(dp);
	return r;
}

int analogix_dp_unbind(analogix_dp*dp){
	int r;
	if(unlikely(!dp))return EINVAL;
	if(dp->output_initialized){
		if((r=display_output_deinit(dp->output))!=0)return r;
		dp->output_initialized=false;
	}
	if(dp->connector_registered){
		if((r=display_connector_unregister(&dp->connector))!=0)return r;
		dp->connector_registered=false;
	}
	if(dp->bridge_registered){
		if((r=display_bridge_unregister(&dp->bridge))!=0)return r;
		dp->bridge_registered=false;
	}
	if(dp->encoder_registered){
		if((r=display_encoder_unregister(&dp->encoder))!=0)return r;
		dp->encoder_registered=false;
	}
	if(dp->aux_registered){
		if((r=display_dp_aux_unregister(&dp->aux))!=0)return r;
		dp->aux_registered=false;
	}
	if(dp->irq_registered){
		irq_disable(dp->irq);
		if((r=irq_unregister_handler(dp->irq,ax_irq,dp))!=0){
			irq_enable(dp->irq);
			return r;
		}
		dp->irq_registered=false;
	}
	ax_power_off(dp);
	if(dp->phy_initialized)phy_exit(dp->data.dp_phy);
	free(dp);
	return 0;
}
