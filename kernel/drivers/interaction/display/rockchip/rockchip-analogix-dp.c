/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip glue for Analogix DisplayPort/eDP controllers.
 */

#define TAG "rockchip-analogix-dp"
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
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/analogix-dp.h"
#include<kernel/soc/clock.h>
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>
#include"rockchip.h"

#define RK_AX_CLOCKS 4U
#define RK_AX_RESETS 2U

typedef struct rk_ax_variant{
	const char*name;
	uint64_t bases[2];
	unsigned base_count;
	unsigned clock_count;
	unsigned reset_count;
	const char*clock_names[RK_AX_CLOCKS];
	const char*reset_names[RK_AX_RESETS];
	uint32_t max_rate_khz;
	uint32_t grf_reg;
	uint8_t grf_bit;
	bool edp;
	bool ssc;
	bool external_phy;
	bool grf_valid;
	bool edp_mode;
}rk_ax_variant;

typedef struct rockchip_analogix_dp{
	display_output output;
	device*dev;
	const rk_ax_variant*variant;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	clk*clocks[RK_AX_CLOCKS];
	reset_control*resets[RK_AX_RESETS];
	regmap*grf;
	phy*dp_phy;
	analogix_dp*controller;
	unsigned irq;
	unsigned port;
	unsigned vp_id;
	bool clocks_on;
	unsigned resets_deasserted;
}rockchip_analogix_dp;

static bool rk_ax_of_bool(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int rk_ax_identify_port(rockchip_analogix_dp*dp){
	uint64_t base=dp->dev->res->real?:dp->dev->res->base;
	for(unsigned i=0;i<dp->variant->base_count;i++)
		if(base==dp->variant->bases[i]){
			dp->port=i;
			return 0;
		}
	return ENODEV;
}

static int rk_ax_grf_write(rockchip_analogix_dp*dp,bool enable){
	uint32_t mask,value,reg;
	if(!dp->variant->grf_valid)return 0;
	if(!dp->grf)return ENODEV;
	mask=(uint32_t)BIT(dp->variant->grf_bit);
	value=enable?mask:0;
	reg=dp->variant->grf_reg;
	if(dp->variant->edp_mode)reg+=dp->port*4U;
	return regmap_write(dp->grf,reg,mask<<16|value);
}

static int rk_ax_mode_valid(void*private,const display_timing*mode){
	rockchip_analogix_dp*dp=private;
	if(unlikely(!dp||!mode||mode->clock_khz>600000U))return ERANGE;
	return 0;
}

static int rk_ax_enable(void*private,const display_timing*mode){
	rockchip_analogix_dp*dp=private;
	int r;
	(void)mode;
	if(unlikely(!dp||!dp->crtc))return EINVAL;
	if((r=rk_ax_grf_write(dp,true))!=0)return r;
	return rockchip_display_select_output(dp->crtc,dp->variant->edp?ROCKCHIP_DISPLAY_OUTPUT_EDP:ROCKCHIP_DISPLAY_OUTPUT_DP,dp->port);
}

static void rk_ax_disable(void*private){
	rockchip_analogix_dp*dp=private;
	if(dp&&dp->variant->edp_mode)(void)rk_ax_grf_write(dp,false);
}

static const analogix_dp_output_ops rk_ax_output_ops={
	.mode_valid=rk_ax_mode_valid,
	.enable=rk_ax_enable,
	.disable=rk_ax_disable,
};

static int rk_ax_get_resources(rockchip_analogix_dp*dp){
	int r;
	for(unsigned i=0;i<dp->variant->clock_count;i++){
		dp->clocks[i]=clk_get(dp->dev,dp->variant->clock_names[i]);
		if(!dp->clocks[i])return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<dp->variant->reset_count;i++){
		dp->resets[i]=reset_control_get(dp->dev,dp->variant->reset_names[i]);
		if(!dp->resets[i])return errno?:EPROBE_DEFER;
	}
	if(dp->variant->grf_valid){
		dp->grf=syscon_regmap_lookup_by_phandle(dp->dev,"rockchip,grf");
		if(!dp->grf)return errno?:EPROBE_DEFER;
	}
	if(dp->variant->external_phy){
		dp->dp_phy=phy_get(dp->dev,"dp");
		if(!dp->dp_phy)dp->dp_phy=phy_get(dp->dev,NULL);
		if(!dp->dp_phy)return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<dp->variant->clock_count;i++){
		if((r=clk_prepare_enable(dp->clocks[i]))!=0){
			while(i--)clk_disable_unprepare(dp->clocks[i]);
			return r;
		}
	}
	dp->clocks_on=true;
	for(unsigned i=0;i<dp->variant->reset_count;i++){
		(void)reset_control_assert(dp->resets[i]);
		usleep(10);
		if((r=reset_control_deassert(dp->resets[i]))!=0){
			(void)reset_control_assert(dp->resets[i]);
			return r;
		}
		dp->resets_deasserted=i+1U;
	}
	return 0;
}

static void rk_ax_put_resources(rockchip_analogix_dp*dp){
	if(!dp)return;
	while(dp->resets_deasserted){
		unsigned i=--dp->resets_deasserted;
		(void)reset_control_assert(dp->resets[i]);
	}
	for(unsigned i=0;i<RK_AX_RESETS;i++){
		reset_control_put(dp->resets[i]);
		dp->resets[i]=NULL;
	}
	phy_put(dp->dp_phy),dp->dp_phy=NULL;
	if(dp->clocks_on)for(unsigned i=dp->variant->clock_count;i;i--)
		clk_disable_unprepare(dp->clocks[i-1U]);
	dp->clocks_on=false;
	for(unsigned i=0;i<RK_AX_CLOCKS;i++){
		clk_put(dp->clocks[i]);
		dp->clocks[i]=NULL;
	}
	dp->grf=NULL;
}

static int rockchip_analogix_dp_probe(device*dev){
	rockchip_analogix_dp*dp;
	const rk_ax_variant*variant;
	display_pipeline*pipeline;
	analogix_dp_plat_data data;
	irq_type type;
	const char*name;
	int r;
	bool invalid=!dev||!(dp=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x1000U;
	if(unlikely(invalid))return ENODEV;
	if(!(pipeline=rockchip_display_pipeline()))return EPROBE_DEFER;
	dp->dev=dev,dp->variant=variant,dp->pipeline=pipeline;
	if((r=rk_ax_identify_port(dp))!=0)return r;
	if((r=rockchip_display_find_endpoint(dev,0,&dp->plane,&dp->crtc,&dp->vp_id))!=0)return r;
	if((r=rk_ax_get_resources(dp))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&dp->irq,&type))!=0)goto fail;
	name=variant->edp?(dp->port?"eDP-2":"eDP-1"):
		(dp->port?"DP-2":"DP-1");
	data=(analogix_dp_plat_data){
		.output_name=name,
		.max_link_rate_khz=variant->max_rate_khz,
		.max_lanes=4U,
		.dp_phy=dp->dp_phy,
		.private=dp,
		.output_ops=&rk_ax_output_ops,
		.edp=variant->edp,
		.ssc=variant->ssc,
		.force_hpd=rk_ax_of_bool(dev,"force-hpd"),
	};
	r=analogix_dp_bind(
		&dp->controller,&dp->output,dev,(void*)(uintptr_t)dev->res->base,dev->res->length,dp->irq,pipeline,dp->plane,dp->crtc,&data
	);
	if(r)goto fail;
	dev_info(dev,"%s Analogix %s%u routed to VP%u",variant->name,variant->edp?"eDP":"DP",dp->port,dp->vp_id);
	return 0;
fail:
	rk_ax_put_resources(dp);
	return r;
}

static int rockchip_analogix_dp_remove(device*dev){
	rockchip_analogix_dp*dp=dev?dev->data:NULL;
	int r;
	if(unlikely(!dp))return EINVAL;
	if(dp->controller){
		if((r=analogix_dp_unbind(dp->controller))!=0)return r;
		dp->controller=NULL;
	}
	rk_ax_put_resources(dp);
	return 0;
}

static const rk_ax_variant rk3288_dp={
	.name="RK3288",
	.bases={0xff970000ULL},
	.base_count=1,
	.clock_count=2,
	.clock_names={"dp","pclk"},
	.reset_count=1,
	.reset_names={"dp"},
	.max_rate_khz=540000U,
	.grf_reg=0x025cU,
	.grf_bit=5,
	.ssc=true,
	.grf_valid=true,
};

static const rk_ax_variant rk3399_edp={
	.name="RK3399",
	.bases={0xff970000ULL},
	.base_count=1,
	.clock_count=2,
	.clock_names={"dp","pclk"},
	.reset_count=1,
	.reset_names={"dp"},
	.max_rate_khz=540000U,
	.grf_reg=0x6250U,
	.grf_bit=5,
	.edp=true,
	.ssc=true,
	.grf_valid=true,
};

static const rk_ax_variant rk3568_edp={
	.name="RK3568",
	.bases={0xfe0c0000ULL},
	.base_count=1,
	.clock_count=2,
	.clock_names={"dp","pclk"},
	.reset_count=2,
	.reset_names={"dp","apb"},
	.max_rate_khz=270000U,
	.edp=true,
	.ssc=true,
	.external_phy=true,
};

static const rk_ax_variant rk3588_edp={
	.name="RK3588",
	.bases={0xfdec0000ULL,0xfded0000ULL},
	.base_count=2,
	.clock_count=2,
	.clock_names={"dp","pclk"},
	.reset_count=2,
	.reset_names={"dp","apb"},
	.max_rate_khz=540000U,
	.grf_bit=0,
	.edp=true,
	.external_phy=true,
	.grf_valid=true,
	.edp_mode=true,
};

static const of_match rockchip_analogix_dp_of_match[]={
	{"rockchip,rk3288-dp",&rk3288_dp},
	{"rockchip,rk3399-edp",&rk3399_edp},
	{"rockchip,rk3568-edp",&rk3568_edp},
	{"rockchip,rk3588-edp",&rk3588_edp},
	{NULL,NULL},
};

static display_driver rockchip_analogix_dp_driver={
	.driver={
		.id="rockchip-analogix-dp",
		.name="Rockchip Analogix DisplayPort",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_analogix_dp),
		.probe=rockchip_analogix_dp_probe,
		.remove=rockchip_analogix_dp_remove,
		.of=(of_match*)rockchip_analogix_dp_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_analogix_dp_driver);
