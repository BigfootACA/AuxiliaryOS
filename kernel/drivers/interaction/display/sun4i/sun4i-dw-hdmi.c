/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner glue for the reusable Synopsys DW-HDMI core.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/dw-hdmi.h"
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include"sun4i.h"

typedef struct sun8i_dw_hdmi_variant{
	uint32_t max_pixel_clock_khz;
	const char*name;
}sun8i_dw_hdmi_variant;

typedef struct sun8i_dw_hdmi{
	/* display_output must remain first for display_from_device(). */
	display_output output;
	device*dev;
	clk*iahb;
	clk*isfr;
	clk*tmds;
	reset_control*reset;
	phy*phy;
	dw_hdmi*controller;
	const sun8i_dw_hdmi_variant*variant;
	bool clocks_on;
}sun8i_dw_hdmi;

static int sun8i_dw_hdmi_mode_valid(
	void*private,const display_timing*timing
){
	sun8i_dw_hdmi*h=private;
	bool invalid=!h||!h->variant||!timing;
	if(!invalid)invalid=timing->clock_khz>h->variant->max_pixel_clock_khz;
	if(unlikely(invalid))RET(ERANGE);
	return 0;
}

static int sun8i_dw_hdmi_enable(void*private,const display_timing*timing){
	sun8i_dw_hdmi*h=private;
	int r;
	if(unlikely(!h||!timing))RET(EINVAL);
	if(h->clocks_on)return 0;
	if((r=reset_control_deassert(h->reset))!=0)return r;
	if((r=clk_prepare_enable(h->iahb))!=0)goto fail_reset;
	if((r=clk_prepare_enable(h->isfr))!=0)goto fail_iahb;
	(void)clk_set_rate(h->tmds,(uint64_t)timing->clock_khz*1000U);
	if((r=clk_prepare_enable(h->tmds))!=0)goto fail_isfr;
	h->clocks_on=true;
	return 0;
fail_isfr:
	clk_disable_unprepare(h->isfr);
fail_iahb:
	clk_disable_unprepare(h->iahb);
fail_reset:
	reset_control_assert(h->reset);
	return r;
}

static void sun8i_dw_hdmi_disable(void*private){
	sun8i_dw_hdmi*h=private;
	if(!h||!h->clocks_on)return;
	clk_disable_unprepare(h->tmds);
	clk_disable_unprepare(h->isfr);
	clk_disable_unprepare(h->iahb);
	reset_control_assert(h->reset);
	h->clocks_on=false;
}

static int sun8i_dw_hdmi_probe(device*dev){
	const sun8i_dw_hdmi_variant*variant;
	sun8i_dw_hdmi*h;
	sun4i_display*master;
	display_crtc*crtc;
	display_plane*plane;
	irq_type type;
	unsigned irq;
	int r;
	bool invalid=!dev||!(h=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x5000;
	if(unlikely(invalid))RET(ENODEV);
	if(!(master=sun4i_display_get()))RET(EPROBE_DEFER);
	if(!(crtc=sun4i_tcon_crtc(sun4i_tcon_get())))RET(EPROBE_DEFER);
	if(!(plane=sun8i_mixer_plane(sun8i_mixer_get())))RET(EPROBE_DEFER);
	h->dev=dev,h->variant=variant;
	h->iahb=clk_get(dev,"iahb"),h->isfr=clk_get(dev,"isfr");
	h->tmds=clk_get(dev,"tmds");
	if(!h->iahb||!h->isfr||!h->tmds)RET(errno?:EPROBE_DEFER);
	h->reset=reset_control_get(dev,"ctrl");
	if(!h->reset)RET(errno?:EPROBE_DEFER);
	h->phy=phy_get(dev,"phy");
	if(!h->phy)RET(errno?:EPROBE_DEFER);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	r=dw_hdmi_bind(
		&h->controller,&h->output,dev,(void*)(uintptr_t)dev->res->base,dev->res->length,irq,&master->pipeline,plane,crtc,
		&(dw_hdmi_plat_data){
			.output_name="HDMI-A-1",
			.max_pixel_clock_khz=variant->max_pixel_clock_khz,
			.private=h,
			.hdmi_phy=h->phy,
			.mode_valid=sun8i_dw_hdmi_mode_valid,
			.enable=sun8i_dw_hdmi_enable,
			.disable=sun8i_dw_hdmi_disable,
		}
	);
	if(r)return r;
	dev_info(dev,"%s DW-HDMI output on IRQ %u",variant->name,irq);
	return 0;
}

static const sun8i_dw_hdmi_variant sun8i_a83t_dw_hdmi={.max_pixel_clock_khz=297000,.name="A83T"};
static const sun8i_dw_hdmi_variant sun8i_h3_dw_hdmi={.max_pixel_clock_khz=297000,.name="H3"};
static const sun8i_dw_hdmi_variant sun8i_r40_dw_hdmi={.max_pixel_clock_khz=297000,.name="R40"};
static const sun8i_dw_hdmi_variant sun50i_a64_dw_hdmi={.max_pixel_clock_khz=297000,.name="A64"};
static const sun8i_dw_hdmi_variant sun50i_h6_dw_hdmi={.max_pixel_clock_khz=594000,.name="H6"};
static const sun8i_dw_hdmi_variant sun50i_h616_dw_hdmi={.max_pixel_clock_khz=594000,.name="H616"};

static const of_match sun8i_dw_hdmi_of_match[]={
	{"allwinner,sun8i-a83t-dw-hdmi",&sun8i_a83t_dw_hdmi},
	{"allwinner,sun8i-h3-dw-hdmi",&sun8i_h3_dw_hdmi},
	{"allwinner,sun8i-r40-dw-hdmi",&sun8i_r40_dw_hdmi},
	{"allwinner,sun50i-a64-dw-hdmi",&sun50i_a64_dw_hdmi},
	{"allwinner,sun50i-h6-dw-hdmi",&sun50i_h6_dw_hdmi},
	{"allwinner,sun50i-h616-dw-hdmi",&sun50i_h616_dw_hdmi},
	{NULL,NULL},
};

static display_driver sun8i_dw_hdmi_driver={
	.driver={
		.id="sun8i-dw-hdmi",
		.name="Allwinner DW-HDMI glue",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(sun8i_dw_hdmi),
		.probe=sun8i_dw_hdmi_probe,
		.of=(of_match*)sun8i_dw_hdmi_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
			.console=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(sun8i_dw_hdmi_driver);
