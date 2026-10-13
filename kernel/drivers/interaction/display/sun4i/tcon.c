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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/core/irq.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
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
#define TCON0_IO_POL    0x088
#define TCON0_IO_TRI    0x08c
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

typedef struct sun4i_tcon_variant{
	bool has_channel_1;
	bool polarity_in_channel_0;
	bool supported;
	const char*name;
}sun4i_tcon_variant;

struct sun4i_tcon{
	device*dev;
	uint8_t*base;
	clk*bus;
	clk*channel;
	reset_control*reset;
	unsigned irq;
	display_crtc crtc;
	display_timing mode;
	sun4i_display*master;
	const sun4i_tcon_variant*variant;
	bool channel_on;
};

static sun4i_tcon*active_tcon;

static inline uint32_t tcon_read(sun4i_tcon*t,unsigned reg){
	return mmio_read32(t->base+reg);
}

static inline void tcon_write(sun4i_tcon*t,unsigned reg,uint32_t value){
	mmio_write32(t->base+reg,value);
}

sun4i_tcon*sun4i_tcon_get(void){
	return active_tcon;
}

display_crtc*sun4i_tcon_crtc(sun4i_tcon*tcon){
	return tcon?&tcon->crtc:NULL;
}

static int tcon_mode_valid(display_crtc*crtc,const display_timing*mode){
	bool invalid;
	(void)crtc;
	invalid=!mode;
	if(!invalid)invalid=mode->clock_khz<25000||mode->clock_khz>165000||mode->hdisplay>4096||mode->vdisplay>4096;
	if(unlikely(invalid))RET(ERANGE);
	return 0;
}

static int tcon_atomic_enable(display_crtc*crtc,const display_timing*mode){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	uint32_t bp,pol=BIT(26),ctl;
	unsigned hsync,vsync,vtotal,delay;
	int r;
	if(unlikely(!t||!mode))RET(EINVAL);
	CHKRET(tcon_mode_valid(crtc,mode));
	r=clk_set_rate(t->channel,(uint64_t)mode->clock_khz*1000U);
	if(r&&r!=ENOTSUP)return r;
	if(!t->channel_on){
		CHKRET(clk_prepare_enable(t->channel));
		t->channel_on=true;
	}
	delay=mode->vtotal>mode->vdisplay?
		MIN(mode->vtotal-mode->vdisplay,31U):0;
	ctl=TCON1_ENABLE|TCON1_CLK_DELAY(delay);
	if(mode->flags&DISPLAY_TIMING_INTERLACE)ctl|=TCON1_INTERLACE;
	tcon_write(t,TCON1_CTL,ctl);
	tcon_write(t,TCON1_BASIC0,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	tcon_write(t,TCON1_BASIC1,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	tcon_write(t,TCON1_BASIC2,TCON_SIZE(mode->hdisplay,mode->vdisplay));
	bp=mode->htotal-mode->hsync_start;
	tcon_write(t,TCON1_BASIC3,((mode->htotal-1U)<<16)|(bp-1U));
	bp=mode->vtotal-mode->vsync_start;
	vtotal=(mode->flags&DISPLAY_TIMING_INTERLACE)?mode->vtotal:mode->vtotal*2U;
	tcon_write(t,TCON1_BASIC4,(vtotal<<16)|(bp-1U));
	hsync=mode->hsync_end-mode->hsync_start;
	vsync=mode->vsync_end-mode->vsync_start;
	tcon_write(t,TCON1_BASIC5,((hsync-1U)<<16)|(vsync-1U));
	if(mode->flags&DISPLAY_TIMING_PHSYNC)pol|=BIT(25);
	if(mode->flags&DISPLAY_TIMING_PVSYNC)pol|=BIT(24);
	tcon_write(t,t->variant->polarity_in_channel_0?TCON0_IO_POL:TCON1_IO_POL,pol);
	tcon_write(t,t->variant->polarity_in_channel_0?TCON0_IO_TRI:TCON1_IO_TRI,0);
	tcon_write(t,TCON_GCTL,TCON_GCTL_ENABLE|TCON_GCTL_TCON1);
	tcon_write(t,TCON_GINT0,TCON_VBLANK_ENABLE);
	t->mode=*mode;
	return 0;
}

static void tcon_atomic_disable(display_crtc*crtc){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	if(!t)return;
	tcon_write(t,TCON_GINT0,0);
	tcon_write(t,TCON1_CTL,tcon_read(t,TCON1_CTL)&~TCON1_ENABLE);
	tcon_write(t,TCON_GCTL,tcon_read(t,TCON_GCTL)&~TCON_GCTL_ENABLE);
	if(t->channel_on)clk_disable_unprepare(t->channel),t->channel_on=false;
}

static int tcon_atomic_flush(display_crtc*crtc){
	sun4i_tcon*t=crtc?crtc->private:NULL;
	if(t&&t->master)
		return sun8i_mixer_flush(t->master->mixer,&t->mode);
	return ENODEV;
}

static const display_crtc_ops tcon_crtc_ops={
	.mode_valid=tcon_mode_valid,
	.atomic_enable=tcon_atomic_enable,
	.atomic_disable=tcon_atomic_disable,
	.atomic_flush=tcon_atomic_flush,
};

static bool tcon_irq(unsigned irq,void*arg){
	sun4i_tcon*t=arg;
	uint32_t value;
	(void)irq;
	if(unlikely(!t))return false;
	value=tcon_read(t,TCON_GINT0);
	if(!(value&TCON_VBLANK_PENDING))return false;
	tcon_write(t,TCON_GINT0,value&~TCON_VBLANK_PENDING);
	display_crtc_handle_vblank(&t->crtc);
	return true;
}

static int sun4i_tcon_probe(device*dev){
	const sun4i_tcon_variant*variant;
	sun4i_tcon*t;
	sun4i_display*master;
	sun8i_mixer*mixer;
	irq_type type;
	unsigned irq;
	int r;
	bool invalid=!dev||!(t=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x1000;
	if(unlikely(invalid))RET(ENODEV);
	if(!variant->supported||!variant->has_channel_1)RET(ENOTSUP);
	if(!(master=sun4i_display_get())||!(mixer=sun8i_mixer_get()))RET(EPROBE_DEFER);
	if(active_tcon&&active_tcon!=t)RET(EBUSY);
	t->dev=dev,t->base=(uint8_t*)(uintptr_t)dev->res->base;
	t->master=master,t->variant=variant;
	t->bus=clk_get(dev,"ahb"),t->channel=clk_get(dev,"tcon-ch1");
	if(!t->bus||!t->channel)RET(errno?:EPROBE_DEFER);
	t->reset=reset_control_get(dev,"lcd");
	if(!t->reset)RET(errno?:EPROBE_DEFER);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if(of_is_compatible(&dev->of,"allwinner,sun50i-h6-tcon-tv")){
		if((r=sun8i_tcon_top_configure(0,2,true))!=0)return r;
	}
	CHKRET(reset_control_deassert(t->reset));
	CHKRET(clk_prepare_enable(t->bus));
	tcon_write(t,TCON_GCTL,0);
	tcon_write(t,TCON_GINT0,0);
	t->crtc=(display_crtc){
		.dev=dev,
		.name="sun4i-tcon-tv",
		.ops=&tcon_crtc_ops,
		.channel=1,
		.private=t,
	};
	CHKRET(display_crtc_register(&master->pipeline,&t->crtc));
	CHKRET(sun8i_mixer_bind_crtc(mixer,&t->crtc));
	if((r=irq_register(irq,tcon_irq,t,"sun4i-tcon-vblank"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	t->irq=irq,irq_enable(irq);
	master->tcon=t,active_tcon=t;
	dev_info(dev,"%s CRTC on IRQ %u",variant->name,irq);
	return 0;
}

static const sun4i_tcon_variant tcon_both={.has_channel_1=true,.supported=true,.name="TCON channel 1"};
static const sun4i_tcon_variant tcon_lcd={.has_channel_1=false,.supported=false,.name="TCON LCD"};
static const sun4i_tcon_variant tcon_tv={.has_channel_1=true,.supported=true,.name="TCON TV"};
static const sun4i_tcon_variant tcon_r40_tv={.has_channel_1=true,.polarity_in_channel_0=true,.supported=true,.name="R40 TCON TV"};
static const sun4i_tcon_variant tcon_a80_tv={.has_channel_1=true,.supported=false,.name="A80 TCON TV"};

static const of_match sun4i_tcon_of_match[]={
	{"allwinner,sun4i-a10-tcon",&tcon_both},
	{"allwinner,sun5i-a13-tcon",&tcon_both},
	{"allwinner,sun6i-a31-tcon",&tcon_both},
	{"allwinner,sun6i-a31s-tcon",&tcon_both},
	{"allwinner,sun7i-a20-tcon",&tcon_both},
	{"allwinner,sun7i-a20-tcon0",&tcon_both},
	{"allwinner,sun7i-a20-tcon1",&tcon_both},
	{"allwinner,sun8i-a23-tcon",&tcon_lcd},
	{"allwinner,sun8i-a33-tcon",&tcon_lcd},
	{"allwinner,sun8i-a83t-tcon-lcd",&tcon_lcd},
	{"allwinner,sun8i-a83t-tcon-tv",&tcon_tv},
	{"allwinner,sun8i-h3-tcon-tv",&tcon_tv},
	{"allwinner,sun8i-r40-tcon-tv",&tcon_r40_tv},
	{"allwinner,sun8i-v3s-tcon",&tcon_lcd},
	{"allwinner,sun9i-a80-tcon-lcd",&tcon_lcd},
	{"allwinner,sun9i-a80-tcon-tv",&tcon_a80_tv},
	{"allwinner,sun20i-d1-tcon-lcd",&tcon_lcd},
	{"allwinner,sun20i-d1-tcon-tv",&tcon_r40_tv},
	{"allwinner,sun50i-a64-tcon-lcd",&tcon_lcd},
	{"allwinner,sun50i-a64-tcon-tv",&tcon_tv},
	{"allwinner,sun50i-h6-tcon-tv",&tcon_r40_tv},
	{NULL,NULL},
};

static driver sun4i_tcon_driver={
	.id="sun4i-tcon-tv",
	.name="Allwinner TCON-TV",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun4i_tcon),
	.probe=sun4i_tcon_probe,
	.of=(of_match*)sun4i_tcon_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun4i_tcon_driver);
