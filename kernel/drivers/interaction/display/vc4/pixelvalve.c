/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * BCM2711 PixelValve CRTC, adapted from Linux vc4_crtc.c.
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
#include"vc4.h"

#define PV_CONTROL      0x00
#define PV_V_CONTROL    0x04
#define PV_VSYNCD_EVEN  0x08
#define PV_HORZA        0x0c
#define PV_HORZB        0x10
#define PV_VERTA        0x14
#define PV_VERTB        0x18
#define PV_VERTA_EVEN   0x1c
#define PV_VERTB_EVEN   0x20
#define PV_INTEN        0x24
#define PV_INTSTAT      0x28
#define PV_CONTROL_EN   BIT(0)
#define PV_CONTROL_FIFO_CLR BIT(1)
#define PV_CONTROL_WAIT_HSTART BIT(12)
#define PV_CONTROL_TRIGGER_UNDERFLOW BIT(13)
#define PV_CONTROL_CLR_AT_START BIT(14)
#define PV_CONTROL_FIFO_LEVEL(v) (((v)&0x3fU)<<15)
#define PV_VIDEN        BIT(0)
#define PV_CONTINUOUS   BIT(1)
#define PV_INTERLACE    BIT(4)
#define PV_INT_VFP_START BIT(7)

typedef struct vc4_pv_variant{
	vc4_generation generation;
	unsigned index;
	unsigned channel;
	unsigned pixels_per_clock;
	unsigned fifo_depth;
	const char*name;
}vc4_pv_variant;

struct vc4_pixelvalve{
	device*dev;
	uint8_t*base;
	unsigned irq;
	unsigned index;
	unsigned pixels_per_clock;
	unsigned fifo_depth;
	display_crtc crtc;
	vc4_hvs*hvs;
};

static vc4_pixelvalve*active_pv[VC4_PIXELVALVES];

static inline uint32_t pv_read(vc4_pixelvalve*pv,unsigned reg){
	return mmio_read32(pv->base+reg);
}

static inline void pv_write(vc4_pixelvalve*pv,unsigned reg,uint32_t value){
	mmio_write32(pv->base+reg,value);
}

vc4_pixelvalve*vc4_pixelvalve_get(unsigned index){
	return index<VC4_PIXELVALVES?active_pv[index]:NULL;
}

display_crtc*vc4_pixelvalve_crtc(vc4_pixelvalve*pv){
	return pv?&pv->crtc:NULL;
}

static int vc4_pv_mode_valid(display_crtc*crtc,const display_timing*mode){
	(void)crtc;
	if(unlikely(!mode||mode->clock_khz<25000||mode->clock_khz>600000||mode->hdisplay>4096||mode->vdisplay>4096))RET(ERANGE);
	return 0;
}

static int vc4_pv_enable(display_crtc*crtc,const display_timing*mode){
	vc4_pixelvalve*pv=crtc?crtc->private:NULL;
	uint32_t hsync,hbp,hfp,vsync,vbp,vfp,control,vcontrol;
	if(unlikely(!pv||!mode))RET(EINVAL);
	CHKRET(vc4_pv_mode_valid(crtc,mode));
	hsync=mode->hsync_end-mode->hsync_start;
	hbp=mode->htotal-mode->hsync_end;
	hfp=mode->hsync_start-mode->hdisplay;
	vsync=mode->vsync_end-mode->vsync_start;
	vbp=mode->vtotal-mode->vsync_end;
	vfp=mode->vsync_start-mode->vdisplay;
	CHKRET(vc4_hvs_channel_enable(pv->hvs,crtc->channel,mode));
	pv_write(pv,PV_V_CONTROL,0);
	pv_write(pv,PV_HORZA,(hbp<<16)|hsync);
	pv_write(pv,PV_HORZB,(hfp<<16)|mode->hdisplay);
	pv_write(pv,PV_VERTA,(vbp<<16)|vsync);
	pv_write(pv,PV_VERTB,(vfp<<16)|mode->vdisplay);
	pv_write(pv,PV_VERTA_EVEN,(vbp<<16)|vsync);
	pv_write(pv,PV_VERTB_EVEN,(vfp<<16)|mode->vdisplay);
	pv_write(pv,PV_VSYNCD_EVEN,0);
	control=PV_CONTROL_EN|PV_CONTROL_FIFO_CLR|PV_CONTROL_CLR_AT_START|
		PV_CONTROL_TRIGGER_UNDERFLOW|PV_CONTROL_WAIT_HSTART|
		PV_CONTROL_FIFO_LEVEL(MIN(pv->fifo_depth/2U,63U));
	pv_write(pv,PV_CONTROL,control);
	pv_write(pv,PV_INTSTAT,UINT32_MAX);
	pv_write(pv,PV_INTEN,PV_INT_VFP_START);
	vcontrol=PV_CONTINUOUS|PV_VIDEN;
	if(mode->flags&DISPLAY_TIMING_INTERLACE)vcontrol|=PV_INTERLACE;
	pv_write(pv,PV_V_CONTROL,vcontrol);
	return 0;
}

static void vc4_pv_disable(display_crtc*crtc){
	vc4_pixelvalve*pv=crtc?crtc->private:NULL;
	if(!pv)return;
	pv_write(pv,PV_INTEN,0);
	pv_write(pv,PV_V_CONTROL,pv_read(pv,PV_V_CONTROL)&~PV_VIDEN);
	pv_write(pv,PV_CONTROL,PV_CONTROL_FIFO_CLR);
	vc4_hvs_channel_disable(pv->hvs,crtc->channel);
}

static int vc4_pv_flush(display_crtc*crtc){
	vc4_pixelvalve*pv=crtc?crtc->private:NULL;
	if(pv)
		return vc4_hvs_channel_flush(pv->hvs,crtc->channel);
	return ENODEV;
}

static const display_crtc_ops vc4_pv_crtc_ops={
	.mode_valid=vc4_pv_mode_valid,
	.atomic_enable=vc4_pv_enable,
	.atomic_disable=vc4_pv_disable,
	.atomic_flush=vc4_pv_flush,
};

static bool vc4_pv_irq(unsigned irq,void*arg){
	vc4_pixelvalve*pv=arg;
	uint32_t status;
	(void)irq;
	if(unlikely(!pv))return false;
	status=pv_read(pv,PV_INTSTAT);
	if(!status)return false;
	pv_write(pv,PV_INTSTAT,status);
	if(status&PV_INT_VFP_START)display_crtc_handle_vblank(&pv->crtc);
	return true;
}

static int vc4_pixelvalve_probe(device*dev){
	const vc4_pv_variant*variant;
	vc4_pixelvalve*pv;
	vc4_display*master;
	vc4_hvs*hvs;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(pv=dev->data)||!dev->of.match))RET(ENODEV);
	variant=dev->of.match->data;
	if(unlikely(!variant||!dev->res||dev->res->length<0x30))RET(ENODEV);
	if(!(master=vc4_display_get())||!(hvs=vc4_hvs_get()))RET(EPROBE_DEFER);
	if(unlikely(master->generation!=variant->generation))RET(ENODEV);
	if(unlikely(variant->index>=ARRAYLEN(active_pv)))RET(EOVERFLOW);
	if(active_pv[variant->index]&&active_pv[variant->index]!=pv)RET(EBUSY);
	pv->dev=dev;
	pv->base=(uint8_t*)(uintptr_t)dev->res->base;
	pv->index=variant->index;
	pv->pixels_per_clock=variant->pixels_per_clock;
	pv->fifo_depth=variant->fifo_depth;
	pv->hvs=hvs;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	pv->crtc=(display_crtc){
		.dev=dev,
		.name=variant->name,
		.ops=&vc4_pv_crtc_ops,
		.channel=variant->channel,
		.private=pv,
	};
	CHKRET(display_crtc_register(&master->pipeline,&pv->crtc));
	CHKRET(vc4_hvs_bind_crtc(hvs,&pv->crtc,variant->channel));
	if((r=irq_register(irq,vc4_pv_irq,pv,variant->name))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	pv->irq=irq;
	irq_enable(irq);
	active_pv[variant->index]=pv;
	master->pixelvalves[variant->index]=pv;
	dev_info(
		dev,"%s CRTC, HVS channel %u, IRQ %u",
		variant->name,variant->channel,irq
	);
	return 0;
}

static const vc4_pv_variant bcm2835_pv0={
	VC4_GENERATION_4,0,0,1,64,"pixelvalve-0",
};
static const vc4_pv_variant bcm2835_pv1={
	VC4_GENERATION_4,1,2,1,64,"pixelvalve-1",
};
static const vc4_pv_variant bcm2835_pv2={
	VC4_GENERATION_4,2,1,1,64,"pixelvalve-2",
};
static const vc4_pv_variant bcm2711_pv0={
	VC4_GENERATION_5,0,0,1,64,"pixelvalve-0",
};
static const vc4_pv_variant bcm2711_pv1={
	VC4_GENERATION_5,1,0,1,64,"pixelvalve-1",
};
static const vc4_pv_variant bcm2711_pv2={
	VC4_GENERATION_5,2,1,2,256,"pixelvalve-2",
};
static const vc4_pv_variant bcm2711_pv3={
	VC4_GENERATION_5,3,1,1,64,"pixelvalve-3",
};
static const vc4_pv_variant bcm2711_pv4={
	VC4_GENERATION_5,4,2,2,64,"pixelvalve-4",
};
static const vc4_pv_variant bcm2712_pv0={
	VC4_GENERATION_6,0,0,1,64,"pixelvalve-0",
};
static const vc4_pv_variant bcm2712_pv1={
	VC4_GENERATION_6,1,1,1,64,"pixelvalve-1",
};

static const of_match vc4_pixelvalve_of_match[]={
	{"brcm,bcm2835-pixelvalve0",&bcm2835_pv0},
	{"brcm,bcm2835-pixelvalve1",&bcm2835_pv1},
	{"brcm,bcm2835-pixelvalve2",&bcm2835_pv2},
	{"brcm,bcm2711-pixelvalve0",&bcm2711_pv0},
	{"brcm,bcm2711-pixelvalve1",&bcm2711_pv1},
	{"brcm,bcm2711-pixelvalve2",&bcm2711_pv2},
	{"brcm,bcm2711-pixelvalve3",&bcm2711_pv3},
	{"brcm,bcm2711-pixelvalve4",&bcm2711_pv4},
	{"brcm,bcm2712-pixelvalve0",&bcm2712_pv0},
	{"brcm,bcm2712-pixelvalve1",&bcm2712_pv1},
	{NULL,NULL},
};

static driver vc4_pixelvalve_driver={
	.id="vc4-pixelvalve",
	.name="Broadcom PixelValve",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(vc4_pixelvalve),
	.probe=vc4_pixelvalve_probe,
	.of=(of_match*)vc4_pixelvalve_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(vc4_pixelvalve_driver);
