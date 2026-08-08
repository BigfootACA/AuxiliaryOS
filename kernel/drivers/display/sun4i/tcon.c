/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner timing controller, adapted from Linux sun4i_tcon.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include<kernel/irq.h>
#include<kernel/driver/clock.h>
#include<kernel/reset.h>
#include"sun4i.h"

#define TCON_GCTL       0x000
#define TCON_GINT0      0x004
#define TCON1_CTL       0x090
#define TCON1_BASIC0    0x094
#define TCON1_BASIC1    0x098
#define TCON1_BASIC2    0x09c
#define TCON1_BASIC3    0x0a0
#define TCON1_BASIC4    0x0a4
#define TCON1_BASIC5    0x0a8
#define TCON1_IO_POL    0x0f0
#define TCON1_IO_TRI    0x0f4
#define TCON_GCTL_ENABLE BIT(31)
#define TCON_GCTL_TCON1 BIT(0)
#define TCON1_ENABLE   BIT(31)
#define TCON1_INTERLACE BIT(20)
#define TCON1_CLK_DELAY(n) (((n)&0x1fU)<<4)
#define TCON_VBLANK_ENABLE BIT(30)
#define TCON_VBLANK_PENDING BIT(14)
#define TCON_SIZE(w,h) ((((uint32_t)(w)-1U)<<16)|((uint32_t)(h)-1U))

struct sun4i_tcon{
	device*dev;
	uint8_t*base;
	clk*bus,*channel;
	reset_control*reset;
	unsigned irq;
	drm_crtc crtc;
	drm_mode mode;
	sun4i_drm*master;
	bool channel_on;
};

static sun4i_tcon*active_tcon;

static inline uint32_t tcon_read(sun4i_tcon*t,unsigned reg){
	return mmio_read32(t->base+reg);
}

static inline void tcon_write(sun4i_tcon*t,unsigned reg,uint32_t value){
	mmio_write32(t->base+reg,value);
}

sun4i_tcon*sun4i_tcon_get(void){return active_tcon;}
drm_crtc*sun4i_tcon_crtc(sun4i_tcon*tcon){return tcon?&tcon->crtc:NULL;}

static int tcon_mode_valid(drm_crtc*crtc,const drm_mode*mode){
	(void)crtc;
	if(unlikely(!mode||mode->clock_khz<25000||mode->clock_khz>165000||
	   mode->hdisplay>4096||mode->vdisplay>4096))RET(ERANGE);
	return 0;
}

static int tcon_atomic_enable(drm_crtc*crtc,const drm_mode*mode){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	uint32_t bp,pol=BIT(26),ctl;
	unsigned hsync,vsync,vtotal,delay;
	int r;
	if(unlikely(!t||!mode))RET(EINVAL);
	CHKRET(tcon_mode_valid(crtc,mode));
	if((r=clk_set_rate(t->channel,(uint64_t)mode->clock_khz*1000U))!=0&&
	   r!=ENOTSUP)return r;
	if(!t->channel_on){
		CHKRET(clk_prepare_enable(t->channel));
		t->channel_on=true;
	}
	delay=mode->vtotal>mode->vdisplay?
		MIN(mode->vtotal-mode->vdisplay,31U):0;
	ctl=TCON1_ENABLE|TCON1_CLK_DELAY(delay);
	if(mode->flags&DRM_MODE_INTERLACE)ctl|=TCON1_INTERLACE;
	tcon_write(t,TCON1_CTL,ctl);
	tcon_write(t,TCON1_BASIC0,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	tcon_write(t,TCON1_BASIC1,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	tcon_write(t,TCON1_BASIC2,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	bp=mode->htotal-mode->hsync_start;
	tcon_write(t,TCON1_BASIC3,((mode->htotal-1U)<<16)|(bp-1U));
	bp=mode->vtotal-mode->vsync_start;
	vtotal=(mode->flags&DRM_MODE_INTERLACE)?mode->vtotal:mode->vtotal*2U;
	tcon_write(t,TCON1_BASIC4,(vtotal<<16)|(bp-1U));
	hsync=mode->hsync_end-mode->hsync_start;
	vsync=mode->vsync_end-mode->vsync_start;
	tcon_write(t,TCON1_BASIC5,((hsync-1U)<<16)|(vsync-1U));
	if(mode->flags&DRM_MODE_PHSYNC)pol|=BIT(25);
	if(mode->flags&DRM_MODE_PVSYNC)pol|=BIT(24);
	tcon_write(t,TCON1_IO_POL,pol);
	tcon_write(t,TCON1_IO_TRI,0);
	tcon_write(t,TCON_GCTL,TCON_GCTL_ENABLE|TCON_GCTL_TCON1);
	tcon_write(t,TCON_GINT0,TCON_VBLANK_ENABLE);
	t->mode=*mode;
	return 0;
}

static void tcon_atomic_disable(drm_crtc*crtc){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	if(!t)return;
	tcon_write(t,TCON_GINT0,0);
	tcon_write(t,TCON1_CTL,tcon_read(t,TCON1_CTL)&~TCON1_ENABLE);
	tcon_write(t,TCON_GCTL,tcon_read(t,TCON_GCTL)&~TCON_GCTL_ENABLE);
	if(t->channel_on)clk_disable_unprepare(t->channel),t->channel_on=false;
}

static int tcon_atomic_flush(drm_crtc*crtc){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	return t&&t->master?sun8i_mixer_flush(t->master->mixer,&t->mode):ENODEV;
}

static const drm_crtc_ops tcon_crtc_ops={
	.mode_valid=tcon_mode_valid,.atomic_enable=tcon_atomic_enable,
	.atomic_disable=tcon_atomic_disable,.atomic_flush=tcon_atomic_flush,
};

static bool tcon_irq(unsigned irq,void*arg){
	sun4i_tcon*t=arg;
	uint32_t value;
	(void)irq;
	if(unlikely(!t))return false;
	value=tcon_read(t,TCON_GINT0);
	if(!(value&TCON_VBLANK_PENDING))return false;
	tcon_write(t,TCON_GINT0,value&~TCON_VBLANK_PENDING);
	drm_crtc_handle_vblank(&t->crtc);
	return true;
}

static int sun4i_tcon_probe(device*dev){
	sun4i_tcon*t;
	sun4i_drm*master;
	sun8i_mixer*mixer;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(t=dev->data)||!dev->res||dev->res->length<0x1000))
		RET(ENODEV);
	if(!(master=sun4i_drm_get())||!(mixer=sun8i_mixer_get()))RET(EPROBE_DEFER);
	if(active_tcon&&active_tcon!=t)RET(EBUSY);
	t->dev=dev,t->base=(uint8_t*)(uintptr_t)dev->res->base,t->master=master;
	t->bus=clk_get(dev,"ahb"),t->channel=clk_get(dev,"tcon-ch1");
	if(!t->bus||!t->channel)RET(errno?:EPROBE_DEFER);
	t->reset=reset_control_get(dev,"lcd");
	if(!t->reset)RET(errno?:EPROBE_DEFER);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	CHKRET(reset_control_deassert(t->reset));
	CHKRET(clk_prepare_enable(t->bus));
	tcon_write(t,TCON_GCTL,0),tcon_write(t,TCON_GINT0,0);
	t->crtc=(drm_crtc){.dev=dev,.name="sun4i-tcon-tv",
		.ops=&tcon_crtc_ops,.channel=1,.private=t};
	CHKRET(drm_crtc_register(&master->drm,&t->crtc));
	CHKRET(sun8i_mixer_bind_crtc(mixer,&t->crtc));
	if((r=irq_register(irq,tcon_irq,t,"sun4i-tcon-vblank"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	t->irq=irq,irq_enable(irq);
	master->tcon=t,active_tcon=t;
	dev_info(dev,"TCON-TV CRTC on IRQ %u",irq);
	return 0;
}

static const of_match sun4i_tcon_of_match[]={
	{"allwinner,sun8i-h3-tcon-tv",NULL},
	{"allwinner,sun8i-a83t-tcon-tv",NULL},
	{NULL,NULL},
};

static driver sun4i_tcon_driver={
	.id="sun4i-tcon-tv",.name="Allwinner TCON-TV",
	.type=DRIVER_GENERIC,.data_size=sizeof(sun4i_tcon),
	.probe=sun4i_tcon_probe,.of=(of_match*)sun4i_tcon_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(sun4i_tcon_driver);
