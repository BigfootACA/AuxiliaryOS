/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * BCM2711 dual HDMI display driver, adapted from Linux vc4_hdmi.c.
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
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/core/irq.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include"vc4.h"

#define VC5_HDMI_HORZA   0x0e4
#define VC5_HDMI_HORZB   0x0e8
#define VC5_HDMI_VERTA0  0x0ec
#define VC5_HDMI_VERTB0  0x0f0
#define VC5_HDMI_VERTA1  0x0f4
#define VC5_HDMI_VERTB1  0x0f8
#define VC5_HDMI_HOTPLUG 0x1a8
#define VC5_PHY_RESET    0x000
#define VC5_PHY_POWERDOWN 0x004
#define VC5_PHY_CTL0     0x008
#define VC5_PHY_CTL1     0x00c
#define VC5_PHY_CTL2     0x010
#define VC5_PHY_CTL3     0x014
#define VC5_PHY_CLK_DIV  0x028
#define VC5_PHY_PLL_CFG  0x034
#define VC5_HD_VID_CTL0  0x044
#define VC5_HD_VID_CTL1  0x048
#define VC5_VID_ENABLE   BIT(31)
#define VC5_VID_UNDERFLOW BIT(30)
#define VC5_VID_FRAME_RESET BIT(29)
#define VC5_VID_VSYNC_LOW BIT(28)
#define VC5_VID_HSYNC_LOW BIT(27)
#define VC5_VID_CLRRGB   BIT(23)
#define VC5_VID_BLANK_INSERT BIT(16)

typedef struct vc4_hdmi_variant{
	vc4_generation generation;
	unsigned index;
	unsigned pixelvalve;
	uint32_t max_pixel_clock_khz;
	const char*output_name;
	bool supported;
}vc4_hdmi_variant;

typedef struct vc4_hdmi{
	/* Must remain first: device::data is a display_device at offset zero. */
	display_output output;
	device*dev;
	uint8_t*hdmi;
	uint8_t*dvp;
	uint8_t*phy;
	uint8_t*hd;
	clk*hdmi_clock;
	clk*bvb_clock;
	clk*audio_clock;
	clk*cec_clock;
	reset_control*reset;
	unsigned index;
	unsigned hpd_irq[2];
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	vc4_display*master;
	const vc4_hdmi_variant*variant;
	bool clocks_on;
}vc4_hdmi;

static device_mem*vc4_resource(device*dev,unsigned index){
	device_mem*res=dev?dev->res:NULL;
	while(res&&index--)res=res->next;
	return res;
}

static inline uint32_t vc4_hdmi_read(vc4_hdmi*h,unsigned reg){
	return mmio_read32(h->hdmi+reg);
}

static inline void vc4_hdmi_write(vc4_hdmi*h,unsigned reg,uint32_t value){
	mmio_write32(h->hdmi+reg,value);
}

static int vc4_hdmi_mode_valid(display_encoder*encoder,const display_timing*mode){
	vc4_hdmi*h=encoder?encoder->private:NULL;
	if(unlikely(!h||!h->variant||!mode||mode->clock_khz<25000))RET(ERANGE);
	if(unlikely(mode->clock_khz>h->variant->max_pixel_clock_khz||mode->hdisplay>4096||mode->vdisplay>2160))RET(ERANGE);
	return 0;
}

static int vc4_hdmi_clocks_enable(display_encoder*encoder,const display_timing*mode){
	vc4_hdmi*h=encoder?encoder->private:NULL;
	int r;
	if(unlikely(!h||!mode))RET(EINVAL);
	if(h->clocks_on)return 0;
	CHKRET(reset_control_deassert(h->reset));
	if((r=clk_prepare_enable(h->hdmi_clock))!=0)return r;
	if((r=clk_prepare_enable(h->bvb_clock))!=0)goto fail_hdmi;
	if((r=clk_prepare_enable(h->audio_clock))!=0)goto fail_bvb;
	if((r=clk_prepare_enable(h->cec_clock))!=0)goto fail_audio;
	(void)clk_set_rate(h->hdmi_clock,(uint64_t)mode->clock_khz*1000U);
	h->clocks_on=true;
	return 0;
fail_audio:
	clk_disable_unprepare(h->audio_clock);
fail_bvb:
	clk_disable_unprepare(h->bvb_clock);
fail_hdmi:
	clk_disable_unprepare(h->hdmi_clock);
	return r;
}

static void vc4_hdmi_clocks_disable(display_encoder*encoder){
	vc4_hdmi*h=encoder?encoder->private:NULL;
	if(!h||!h->clocks_on)return;
	clk_disable_unprepare(h->cec_clock);
	clk_disable_unprepare(h->audio_clock);
	clk_disable_unprepare(h->bvb_clock);
	clk_disable_unprepare(h->hdmi_clock);
	h->clocks_on=false;
}

static const display_encoder_ops vc4_hdmi_encoder_ops={
	.mode_valid=vc4_hdmi_mode_valid,
	.atomic_enable=vc4_hdmi_clocks_enable,
	.atomic_disable=vc4_hdmi_clocks_disable,
};

static int vc4_hdmi_bridge_valid(display_bridge*bridge,const display_timing*mode){
	vc4_hdmi*h=bridge?bridge->private:NULL;
	if(h)
		return vc4_hdmi_mode_valid(&h->encoder,mode);
	return EINVAL;
}

static void vc4_hdmi_set_timings(vc4_hdmi*h,const display_timing*m){
	uint32_t hfp=m->hsync_start-m->hdisplay;
	uint32_t hsync=m->hsync_end-m->hsync_start;
	uint32_t hbp=m->htotal-m->hsync_end;
	uint32_t vfp=m->vsync_start-m->vdisplay;
	uint32_t vsync=m->vsync_end-m->vsync_start;
	uint32_t vbp=m->vtotal-m->vsync_end;
	uint32_t horza=(m->hdisplay&0x3fffU)|((hfp&0x1fffU)<<16);
	uint32_t horzb=(hsync&0x3ffU)|((hbp&0x3ffU)<<16);
	uint32_t verta=(m->vdisplay&0x1fffU)|((vfp&0x7fU)<<16)|
		((vsync&0x1fU)<<24);
	uint32_t vertb=vbp&0x1ffU;
	uint32_t vid=VC5_VID_ENABLE|VC5_VID_UNDERFLOW|VC5_VID_FRAME_RESET|
		VC5_VID_CLRRGB|VC5_VID_BLANK_INSERT;
	if(m->flags&DISPLAY_TIMING_PHSYNC)horza|=BIT(14);else vid|=VC5_VID_HSYNC_LOW;
	if(m->flags&DISPLAY_TIMING_PVSYNC)horza|=BIT(15);else vid|=VC5_VID_VSYNC_LOW;
	vc4_hdmi_write(h,VC5_HDMI_HORZA,horza);
	vc4_hdmi_write(h,VC5_HDMI_HORZB,horzb);
	vc4_hdmi_write(h,VC5_HDMI_VERTA0,verta);
	vc4_hdmi_write(h,VC5_HDMI_VERTA1,verta);
	vc4_hdmi_write(h,VC5_HDMI_VERTB0,vertb);
	vc4_hdmi_write(h,VC5_HDMI_VERTB1,vertb+((m->flags&DISPLAY_TIMING_INTERLACE)?1U:0U));
	mmio_write32(h->hd+(h->index?VC5_HD_VID_CTL1:VC5_HD_VID_CTL0),vid);
}

static int vc4_hdmi_bridge_enable(display_bridge*bridge,const display_timing*mode){
	vc4_hdmi*h=bridge?bridge->private:NULL;
	uint32_t divider;
	if(unlikely(!h||!h->clocks_on||!mode))RET(EINVAL);
	divider=MAX(1U,(uint32_t)(108000U/mode->clock_khz));
	mmio_write32(h->phy+VC5_PHY_POWERDOWN,0);
	mmio_write32(h->phy+VC5_PHY_RESET,0);
	mmio_write32(h->phy+VC5_PHY_CLK_DIV,divider);
	mmio_write32(h->phy+VC5_PHY_PLL_CFG,0x00020851U);
	mmio_write32(h->phy+VC5_PHY_CTL0,0x0000000fU);
	mmio_write32(h->phy+VC5_PHY_CTL1,0x0000000fU);
	mmio_write32(h->phy+VC5_PHY_CTL2,0x0000000fU);
	mmio_write32(h->phy+VC5_PHY_CTL3,0x0000000fU);
	mmio_write32(h->phy+VC5_PHY_RESET,1);
	vc4_hdmi_set_timings(h,mode);
	return 0;
}

static void vc4_hdmi_bridge_disable(display_bridge*bridge){
	vc4_hdmi*h=bridge?bridge->private:NULL;
	uint32_t reg;
	if(!h)return;
	reg=h->index?VC5_HD_VID_CTL1:VC5_HD_VID_CTL0;
	mmio_write32(h->hd+reg,mmio_read32(h->hd+reg)&~VC5_VID_ENABLE);
	mmio_write32(h->phy+VC5_PHY_POWERDOWN,UINT32_MAX);
}

static const display_bridge_ops vc4_hdmi_bridge_ops={
	.mode_valid=vc4_hdmi_bridge_valid,
	.atomic_enable=vc4_hdmi_bridge_enable,
	.atomic_disable=vc4_hdmi_bridge_disable,
};

static display_connector_status vc4_hdmi_detect(display_connector*connector){
	vc4_hdmi*h=connector?connector->private:NULL;
	uint32_t status;
	if(!h)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	status=vc4_hdmi_read(h,VC5_HDMI_HOTPLUG);
	if(status&BIT(0))return DISPLAY_CONNECTOR_STATUS_CONNECTED;
	return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
}

static int vc4_hdmi_get_modes(display_connector*connector,display_timing*modes,size_t capacity){
	(void)connector;
	(void)modes;
	(void)capacity;
	return 0;
}

static int vc4_hdmi_connector_valid(display_connector*connector,const display_timing*mode){
	vc4_hdmi*h=connector?connector->private:NULL;
	if(h)
		return vc4_hdmi_mode_valid(&h->encoder,mode);
	return EINVAL;
}

static const display_connector_ops vc4_hdmi_connector_ops={
	.detect=vc4_hdmi_detect,
	.get_modes=vc4_hdmi_get_modes,
	.mode_valid=vc4_hdmi_connector_valid,
};

static bool vc4_hdmi_hpd_irq(unsigned irq,void*arg){
	vc4_hdmi*h=arg;
	(void)irq;
	return h!=NULL;
}

static int vc4_hdmi_probe(device*dev){
	const vc4_hdmi_variant*variant;
	device_mem*res;
	vc4_hdmi*h;
	vc4_display*master;
	vc4_hvs*hvs;
	vc4_pixelvalve*pv;
	display_crtc*crtc;
	display_plane*plane;
	irq_type hpd_type[2];
	unsigned hpd_irq[2];
	int r;
	if(unlikely(!dev||!(h=dev->data)||!dev->of.match))RET(EINVAL);
	variant=dev->of.match->data;
	if(unlikely(!variant))RET(EINVAL);
	if(!(master=vc4_display_get()))RET(EPROBE_DEFER);
	if(unlikely(master->generation!=variant->generation))RET(ENODEV);
	/* VC4 and VC6 use different HDMI and PHY register programming. */
	if(!variant->supported)RET(ENOTSUP);
	if(!(hvs=vc4_hvs_get()))RET(EPROBE_DEFER);
	if(!(pv=vc4_pixelvalve_get(variant->pixelvalve)))RET(EPROBE_DEFER);
	if(!(crtc=vc4_pixelvalve_crtc(pv)))RET(EPROBE_DEFER);
	if(!(plane=vc4_hvs_plane(hvs,crtc->channel)))RET(EPROBE_DEFER);
	if(!(res=vc4_resource(dev,0))||res->length<0x200)RET(ENODEV);
	h->hdmi=(uint8_t*)(uintptr_t)res->base;
	if(!(res=vc4_resource(dev,1))||res->length<0x100)RET(ENODEV);
	h->dvp=(uint8_t*)(uintptr_t)res->base;
	if(!(res=vc4_resource(dev,2))||res->length<0x60)RET(ENODEV);
	h->phy=(uint8_t*)(uintptr_t)res->base;
	if(!(res=vc4_resource(dev,8))||res->length<0x80)RET(ENODEV);
	h->hd=(uint8_t*)(uintptr_t)res->base;
	h->dev=dev;
	h->master=master;
	h->index=variant->index;
	h->variant=variant;
	h->hdmi_clock=clk_get(dev,"hdmi");
	h->bvb_clock=clk_get(dev,"bvb");
	h->audio_clock=clk_get(dev,"audio");
	h->cec_clock=clk_get(dev,"cec");
	if(!h->hdmi_clock||!h->bvb_clock||!h->audio_clock||!h->cec_clock)
		RET(errno?:EPROBE_DEFER);
	h->reset=reset_control_get(dev,NULL);
	if(!h->reset)RET(errno?:EPROBE_DEFER);
	for(unsigned i=0;i<ARRAYLEN(hpd_irq);i++)
		if((r=of_irq_get(&dev->of,4+(int)i,&hpd_irq[i],&hpd_type[i]))!=0)
			return r;
	h->encoder=(display_encoder){
		.dev=dev,
		.name=variant->output_name,
		.ops=&vc4_hdmi_encoder_ops,
		.type=DISPLAY_ENCODER_TMDS,
		.private=h,
	};
	CHKRET(display_encoder_register(&master->pipeline,&h->encoder));
	h->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(h->encoder.index);
	h->bridge=(display_bridge){
		.dev=dev,
		.name="vc5-hdmi-phy",
		.ops=&vc4_hdmi_bridge_ops,
		.private=h,
	};
	CHKRET(display_bridge_register(&master->pipeline,&h->bridge));
	h->connector=(display_connector){
		.dev=dev,
		.name=variant->output_name,
		.ops=&vc4_hdmi_connector_ops,
		.type=DISPLAY_CONNECTOR_HDMIA,
		.bridge=&h->bridge,
		.private=h,
	};
	CHKRET(display_connector_register(&master->pipeline,&h->connector));
	for(unsigned i=0;i<2;i++){
		r=irq_register(
			hpd_irq[i],vc4_hdmi_hpd_irq,h,variant->output_name
		);
		if(r){
			for(unsigned j=0;j<i;j++)
				irq_unregister_handler(hpd_irq[j],vc4_hdmi_hpd_irq,h);
			return r;
		}
		if(hpd_type[i]!=IRQ_TYPE_NONE)(void)irq_set_type(hpd_irq[i],hpd_type[i]);
		h->hpd_irq[i]=hpd_irq[i];
		irq_enable(hpd_irq[i]);
	}
	r=display_output_init(
		&h->output,dev,&master->pipeline,plane,crtc,
		&h->encoder,&h->connector,NULL,0
	);
	if(r)return r;
	dev_info(
		dev,"%s routed through pixelvalve-%u",
		variant->output_name,variant->pixelvalve
	);
	return 0;
}

static const vc4_hdmi_variant bcm2835_hdmi={
	VC4_GENERATION_4,0,2,162000,"HDMI-A-1",false,
};
static const vc4_hdmi_variant bcm2711_hdmi0={
	VC4_GENERATION_5,0,2,340000,"HDMI-A-1",true,
};
static const vc4_hdmi_variant bcm2711_hdmi1={
	VC4_GENERATION_5,1,4,340000,"HDMI-A-2",true,
};
static const vc4_hdmi_variant bcm2712_hdmi0={
	VC4_GENERATION_6,0,0,600000,"HDMI-A-1",false,
};
static const vc4_hdmi_variant bcm2712_hdmi1={
	VC4_GENERATION_6,1,1,600000,"HDMI-A-2",false,
};

static const of_match vc4_hdmi_of_match[]={
	{"brcm,bcm2835-hdmi",&bcm2835_hdmi},
	{"brcm,bcm2711-hdmi0",&bcm2711_hdmi0},
	{"brcm,bcm2711-hdmi1",&bcm2711_hdmi1},
	{"brcm,bcm2712-hdmi0",&bcm2712_hdmi0},
	{"brcm,bcm2712-hdmi1",&bcm2712_hdmi1},
	{NULL,NULL},
};

static display_driver vc4_hdmi_driver={
	.driver={
		.id="vc4-hdmi",
		.name="Broadcom VC5 HDMI",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(vc4_hdmi),
		.probe=vc4_hdmi_probe,
		.of=(of_match*)vc4_hdmi_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
			.console=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(vc4_hdmi_driver);
