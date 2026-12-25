/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip RK3576/RK3588 glue for Synopsys DesignWare DisplayPort.
 */

#define TAG "rockchip-dw-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/dw-dp.h"
#include<kernel/soc/clock.h>
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include"rockchip.h"

#define RK_DW_DP_CLOCKS 5U

typedef struct rk_dw_dp_variant{
	const char*name;
	uint64_t bases[2];
	unsigned base_count;
	dw_dp_pixel_mode pixel_mode;
}rk_dw_dp_variant;

typedef struct rockchip_dw_dp{
	display_output output;
	device*dev;
	const rk_dw_dp_variant*variant;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	clk*clocks[RK_DW_DP_CLOCKS];
	reset_control*reset;
	phy*dp_phy;
	dw_dp*controller;
	unsigned irq;
	unsigned port;
	unsigned vp_id;
	unsigned clock_count;
	bool clocks_on;
	bool reset_deasserted;
}rockchip_dw_dp;

static int rk_dp_identify_port(rockchip_dw_dp*dp){
	uint64_t base=dp->dev->res->real?:dp->dev->res->base;
	for(unsigned i=0;i<dp->variant->base_count;i++)
		if(base==dp->variant->bases[i]){
			dp->port=i;
			return 0;
		}
	return ENODEV;
}

static int rk_dp_mode_valid(void*private,const display_timing*mode){
	rockchip_dw_dp*dp=private;
	uint32_t hfront,hsync,hback;
	if(unlikely(!dp||!mode))return EINVAL;
	hfront=mode->hsync_start-mode->hdisplay;
	hsync=mode->hsync_end-mode->hsync_start;
	hback=mode->htotal-mode->hsync_end;
	/* Synopsys input timing restrictions documented by the IP integration. */
	if((hfront&1U)||hsync<9U||hback<16U)return ERANGE;
	return 0;
}

static int rk_dp_enable(void*private,const display_timing*mode){
	rockchip_dw_dp*dp=private;
	(void)mode;
	if(unlikely(!dp||!dp->crtc))return EINVAL;
	return rockchip_display_select_output(dp->crtc,ROCKCHIP_DISPLAY_OUTPUT_DP,dp->port);
}

static void rk_dp_disable(void*private){
	(void)private;
}

static const dw_dp_output_ops rk_dp_output_ops={
	.mode_valid=rk_dp_mode_valid,
	.enable=rk_dp_enable,
	.disable=rk_dp_disable,
};

static int rk_dp_get_clocks(rockchip_dw_dp*dp){
	static const char*const names[RK_DW_DP_CLOCKS]={
		"apb","aux","hdcp","i2s","spdif",
	};
	for(unsigned i=0;i<RK_DW_DP_CLOCKS;i++){
		dp->clocks[i]=i<3U?clk_get(dp->dev,names[i]):
			clk_get_optional(dp->dev,names[i]);
		if(!dp->clocks[i]&&i<3U)return errno?:EPROBE_DEFER;
		if(dp->clocks[i])dp->clock_count=i+1U;
	}
	return 0;
}

static int rk_dp_enable_clocks(rockchip_dw_dp*dp){
	for(unsigned i=0;i<RK_DW_DP_CLOCKS;i++)if(dp->clocks[i]){
		int r=clk_prepare_enable(dp->clocks[i]);
		if(r){
			while(i--)if(dp->clocks[i])clk_disable_unprepare(dp->clocks[i]);
			return r;
		}
	}
	dp->clocks_on=true;
	return 0;
}

static void rk_dp_put_clocks(rockchip_dw_dp*dp){
	if(!dp)return;
	if(dp->clocks_on)for(unsigned i=RK_DW_DP_CLOCKS;i;i--)
		if(dp->clocks[i-1U])clk_disable_unprepare(dp->clocks[i-1U]);
	dp->clocks_on=false;
	for(unsigned i=0;i<RK_DW_DP_CLOCKS;i++){
		clk_put(dp->clocks[i]);dp->clocks[i]=NULL;
	}
}

static void rk_dp_put_resources(rockchip_dw_dp*dp){
	if(!dp)return;
	if(dp->reset_deasserted&&dp->reset)
		(void)reset_control_assert(dp->reset);
	dp->reset_deasserted=false;
	reset_control_put(dp->reset),dp->reset=NULL;
	phy_put(dp->dp_phy),dp->dp_phy=NULL;
	rk_dp_put_clocks(dp);
}

static int rockchip_dw_dp_probe(device*dev){
	rockchip_dw_dp*dp;
	const rk_dw_dp_variant*variant;
	display_pipeline*pipeline;
	dw_dp_plat_data data;
	irq_type type;
	const char*name;
	int r;
	bool invalid=!dev||!(dp=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x4000U;
	if(unlikely(invalid))return ENODEV;
	if(!(pipeline=rockchip_display_pipeline()))return EPROBE_DEFER;
	dp->dev=dev,dp->variant=variant,dp->pipeline=pipeline;
	if((r=rk_dp_identify_port(dp))!=0)return r;
	if((r=rockchip_display_find_endpoint(dev,0,&dp->plane,&dp->crtc,&dp->vp_id))!=0)return r;
	if((r=rk_dp_get_clocks(dp))!=0)goto fail;
	if((r=rk_dp_enable_clocks(dp))!=0)goto fail;
	dp->reset=reset_control_get_index(dev,0);
	if(!dp->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=reset_control_deassert(dp->reset))!=0)goto fail;
	dp->reset_deasserted=true;
	dp->dp_phy=phy_get(dev,NULL);
	if(!dp->dp_phy){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&dp->irq,&type))!=0)goto fail;
	name=dp->port?"DP-2":"DP-1";
	data=(dw_dp_plat_data){
		.output_name=name,
		.max_link_rate_khz=810000U,
		.max_lanes=4U,
		.pixel_mode=variant->pixel_mode,
		.dp_phy=dp->dp_phy,
		.private=dp,
		.output_ops=&rk_dp_output_ops,
	};
	r=dw_dp_bind(
		&dp->controller,&dp->output,dev,(void*)(uintptr_t)dev->res->base,dev->res->length,dp->irq,pipeline,dp->plane,dp->crtc,&data
	);
	if(r)goto fail;
	dev_info(dev,"%s DW-DP%u routed to VP%u",variant->name,dp->port,dp->vp_id);
	return 0;
fail:
	rk_dp_put_resources(dp);
	return r;
}

static int rockchip_dw_dp_remove(device*dev){
	rockchip_dw_dp*dp=dev?dev->data:NULL;
	int r;
	if(unlikely(!dp))return EINVAL;
	if(dp->controller){
		if((r=dw_dp_unbind(dp->controller))!=0)return r;
		dp->controller=NULL;
	}
	rk_dp_put_resources(dp);
	return 0;
}

static const rk_dw_dp_variant rk3576_dp={
	.name="RK3576",
	.bases={0x27e40000ULL},
	.base_count=1,
	.pixel_mode=DW_DP_DUAL_PIXEL,
};

static const rk_dw_dp_variant rk3588_dp={
	.name="RK3588",
	.bases={0xfde50000ULL,0xfde60000ULL},
	.base_count=2,
	.pixel_mode=DW_DP_QUAD_PIXEL,
};

static const of_match rockchip_dw_dp_of_match[]={
	{"rockchip,rk3576-dp",&rk3576_dp},
	{"rockchip,rk3588-dp",&rk3588_dp},
	{NULL,NULL},
};

static display_driver rockchip_dw_dp_driver={
	.driver={
		.id="rockchip-dw-dp",
		.name="Rockchip DesignWare DisplayPort",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_dw_dp),
		.probe=rockchip_dw_dp_probe,
		.remove=rockchip_dw_dp_remove,
		.of=(of_match*)rockchip_dw_dp_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_dw_dp_driver);
