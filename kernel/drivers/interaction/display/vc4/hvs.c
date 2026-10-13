/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom HVS5 compositor, adapted from Linux vc4_hvs.c/vc4_plane.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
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
#include<platform.h>
#include"vc4.h"

#define HVS_DISPCTRL       0x0000
#define HVS_DISPSTAT       0x0004
#define HVS_DISPLIST(c)    (0x0020U+(c)*4U)
#define HVS_DISPCTRLX(c)   (0x0040U+(c)*0x10U)
#define HVS_DISPBKGND(c)   (0x0044U+(c)*0x10U)
#define HVS_DISPBASE(c)    (0x004cU+(c)*0x10U)
#define HVS_GLOBAL_ENABLE  BIT(31)
#define HVS_CHANNEL_ENABLE BIT(31)
#define HVS_BACKGROUND_FILL BIT(24)
#define HVS_CTL_VALID      BIT(30)
#define HVS_CTL_END        BIT(31)
#define HVS_CTL_UNITY      BIT(15)
#define HVS_CTL_ALPHA_EXPAND BIT(12)
#define HVS_CTL_RGB_EXPAND BIT(11)
#define HVS_PIXEL_RGBA8888 7U
#define HVS_ORDER_ARGB     2U
#define HVS_ENTRY_WORDS    8U
#define HVS_CHANNEL_WORDS  0x100U

typedef struct vc4_hvs_channel{
	dma_addr_t dma[DISPLAY_PIPELINE_MAX_PLANES];
	size_t size[DISPLAY_PIPELINE_MAX_PLANES];
	size_t count;
}vc4_hvs_channel;

typedef struct vc4_hvs_variant{
	vc4_generation generation;
	unsigned dlist_start;
	size_t minimum_length;
	const char*name;
}vc4_hvs_variant;

struct vc4_hvs{
	device*dev;
	uint8_t*base;
	clk*clock;
	spinlock lock;
	unsigned irq;
	display_plane planes[VC4_HVS_CHANNELS];
	vc4_hvs_channel channels[VC4_HVS_CHANNELS];
	vc4_display*master;
	const vc4_hvs_variant*variant;
};

static vc4_hvs*active_hvs;

static inline uint32_t hvs_read(vc4_hvs*hvs,unsigned reg){
	return mmio_read32(hvs->base+reg);
}

static inline void hvs_write(vc4_hvs*hvs,unsigned reg,uint32_t value){
	mmio_write32(hvs->base+reg,value);
}

vc4_hvs*vc4_hvs_get(void){
	return active_hvs;
}

display_plane*vc4_hvs_plane(vc4_hvs*hvs,unsigned channel){
	return hvs&&channel<VC4_HVS_CHANNELS?&hvs->planes[channel]:NULL;
}

int vc4_hvs_bind_crtc(vc4_hvs*hvs,display_crtc*crtc,unsigned channel){
	if(unlikely(!hvs||!crtc||channel>=VC4_HVS_CHANNELS||crtc->pipeline!=&hvs->master->pipeline))RET(EINVAL);
	hvs->planes[channel].possible_crtcs|=BIT(crtc->index);
	crtc->primary=&hvs->planes[channel];
	crtc->channel=channel;
	return 0;
}

static int vc4_hvs_check(display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count){
	(void)plane;
	(void)crtc;
	if(unlikely(!mode||(!layers&&count)))RET(EINVAL);
	if(count>DISPLAY_PIPELINE_MAX_PLANES)RET(ENOTSUP);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		bool invalid;
		if(!info->state.visible)continue;
		invalid=!layers[i].buffer||info->format!=FORMAT_BGRA8888||
			!info->width||!info->height||info->stride<info->width*4||
			info->buffer_size<info->stride*info->height||info->state.x<0||
			info->state.y<0||(uint64_t)info->state.x+info->width>mode->hdisplay||
			(uint64_t)info->state.y+info->height>mode->vdisplay;
		if(invalid)RET(ENOTSUP);
	}
	return 0;
}

static void vc4_hvs_unmap_channel(vc4_hvs*hvs,unsigned channel){
	vc4_hvs_channel*state=&hvs->channels[channel];
	for(size_t i=0;i<state->count;i++)dma_unmap_single(
		hvs->dev,state->dma[i],state->size[i],DMA_TO_DEVICE
	);
	state->count=0;
}

static int vc4_hvs_commit(display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count){
	vc4_hvs*hvs=plane?plane->private:NULL;
	dma_addr_t mapped[DISPLAY_PIPELINE_MAX_PLANES];
	size_t mapped_size[DISPLAY_PIPELINE_MAX_PLANES]={0};
	uint32_t words[HVS_CHANNEL_WORDS];
	unsigned channel,used=0,word_count=0,start;
	int r;
	if(unlikely(!hvs||!crtc||crtc->channel>=VC4_HVS_CHANNELS))RET(EINVAL);
	CHKRET(vc4_hvs_check(plane,crtc,mode,layers,count));
	for(size_t i=0;i<ARRAYLEN(mapped);i++)mapped[i]=UINT64_MAX;
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		uint32_t alpha;
		if(!info->state.visible)continue;
		mapped[used]=dma_map_single(
			hvs->dev,(void*)layers[i].buffer,info->buffer_size,DMA_TO_DEVICE
		);
		mapped_size[used]=info->buffer_size;
		if(mapped[used]==UINT64_MAX||mapped[used]>UINT32_MAX){
			r=EOVERFLOW;
			goto fail_map;
		}
		if(word_count+HVS_ENTRY_WORDS+1>ARRAYLEN(words)){
			r=ENOSPC;
			goto fail_map;
		}
		alpha=(uint32_t)info->state.opacity*0xfffU/255U;
		words[word_count++]=HVS_CTL_VALID|(HVS_ENTRY_WORDS<<24)|
			(HVS_ORDER_ARGB<<13)|HVS_CTL_UNITY|HVS_CTL_ALPHA_EXPAND|
			HVS_CTL_RGB_EXPAND|HVS_PIXEL_RGBA8888;
		words[word_count++]=((uint32_t)info->state.y<<16)|
			(uint32_t)info->state.x;
		words[word_count++]=(info->state.opaque?BIT(30):0)|(alpha<<4);
		words[word_count++]=((uint32_t)info->height<<16)|(uint32_t)info->width;
		words[word_count++]=0xc0c0c0c0U;
		words[word_count++]=(uint32_t)mapped[used];
		words[word_count++]=0xc0c0c0c0U;
		words[word_count++]=(uint32_t)info->stride;
		used++;
	}
	words[word_count++]=HVS_CTL_END;
	channel=crtc->channel;
	start=channel*HVS_CHANNEL_WORDS;
	spinlock_lock(&hvs->lock);
	for(unsigned i=0;i<word_count;i++)
		hvs_write(hvs,hvs->variant->dlist_start+(start+i)*4U,words[i]);
	hvs_write(hvs,HVS_DISPLIST(channel),start);
	vc4_hvs_unmap_channel(hvs,channel);
	for(unsigned i=0;i<used;i++){
		hvs->channels[channel].dma[i]=mapped[i];
		hvs->channels[channel].size[i]=mapped_size[i];
	}
	hvs->channels[channel].count=used;
	spinlock_unlock(&hvs->lock);
	return 0;
fail_map:
	for(unsigned i=0;i<=used&&i<ARRAYLEN(mapped);i++)if(mapped[i]!=UINT64_MAX)
		dma_unmap_single(hvs->dev,mapped[i],mapped_size[i],DMA_TO_DEVICE);
	return r;
}

static void vc4_hvs_plane_disable(display_plane*plane,display_crtc*crtc){
	vc4_hvs*hvs=plane?plane->private:NULL;
	unsigned channel;
	if(!hvs||!crtc||crtc->channel>=VC4_HVS_CHANNELS)return;
	channel=crtc->channel;
	spinlock_lock(&hvs->lock);
	hvs_write(hvs,hvs->variant->dlist_start+channel*HVS_CHANNEL_WORDS*4U,HVS_CTL_END);
	hvs_write(hvs,HVS_DISPLIST(channel),channel*HVS_CHANNEL_WORDS);
	vc4_hvs_unmap_channel(hvs,channel);
	spinlock_unlock(&hvs->lock);
}

static const display_plane_ops vc4_hvs_plane_ops={
	.check=vc4_hvs_check,
	.commit=vc4_hvs_commit,
	.disable=vc4_hvs_plane_disable,
};

int vc4_hvs_channel_enable(vc4_hvs*hvs,unsigned channel,const display_timing*mode){
	uint32_t base,top;
	if(unlikely(!hvs||channel>=VC4_HVS_CHANNELS||!mode))RET(EINVAL);
	base=channel*1024U;
	top=base+1020U;
	hvs_write(hvs,HVS_DISPBASE(channel),(top<<16)|base);
	hvs_write(hvs,HVS_DISPBKGND(channel),HVS_BACKGROUND_FILL);
	hvs_write(hvs,HVS_DISPCTRLX(channel),HVS_CHANNEL_ENABLE|((mode->hdisplay&0x1fffU)<<16)|(mode->vdisplay&0x1fffU));
	return 0;
}

void vc4_hvs_channel_disable(vc4_hvs*hvs,unsigned channel){
	if(!hvs||channel>=VC4_HVS_CHANNELS)return;
	hvs_write(hvs,HVS_DISPCTRLX(channel),0);
}

int vc4_hvs_channel_flush(vc4_hvs*hvs,unsigned channel){
	if(unlikely(!hvs||channel>=VC4_HVS_CHANNELS))RET(EINVAL);
	mem_barrier();
	hvs_write(hvs,HVS_DISPLIST(channel),channel*HVS_CHANNEL_WORDS);
	return 0;
}

static bool vc4_hvs_irq(unsigned irq,void*arg){
	vc4_hvs*hvs=arg;
	uint32_t status;
	(void)irq;
	if(unlikely(!hvs))return false;
	status=hvs_read(hvs,HVS_DISPSTAT);
	if(!status)return false;
	hvs_write(hvs,HVS_DISPSTAT,status);
	return true;
}

static int vc4_hvs_probe(device*dev){
	const vc4_hvs_variant*variant;
	vc4_hvs*hvs;
	vc4_display*master;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(hvs=dev->data)||!dev->of.match))RET(ENODEV);
	variant=dev->of.match->data;
	if(unlikely(!variant||!dev->res||dev->res->length<variant->minimum_length))RET(ENODEV);
	if(!(master=vc4_display_get()))RET(EPROBE_DEFER);
	if(unlikely(master->generation!=variant->generation))RET(ENODEV);
	/* VC6 uses a different per-channel register block and display-list ABI. */
	if(variant->generation==VC4_GENERATION_6)RET(ENOTSUP);
	if(active_hvs&&active_hvs!=hvs)RET(EBUSY);
	hvs->dev=dev;
	hvs->base=(uint8_t*)(uintptr_t)dev->res->base;
	hvs->master=master;
	hvs->variant=variant;
	spinlock_init(&hvs->lock);
	if(variant->generation>=VC4_GENERATION_5){
		hvs->clock=clk_get(dev,NULL);
		if(!hvs->clock)RET(errno?:EPROBE_DEFER);
	}
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	if(hvs->clock)CHKRET(clk_prepare_enable(hvs->clock));
	hvs_write(hvs,HVS_DISPCTRL,hvs_read(hvs,HVS_DISPCTRL)|HVS_GLOBAL_ENABLE);
	for(unsigned i=0;i<VC4_HVS_CHANNELS;i++){
		hvs->planes[i]=(display_plane){
			.dev=dev,
			.name="vc5-hvs-channel",
			.ops=&vc4_hvs_plane_ops,
			.type=DISPLAY_PLANE_PRIMARY,
			.max_layers=DISPLAY_PIPELINE_MAX_PLANES,
			.private=hvs,
		};
		CHKRET(display_plane_register(&master->pipeline,&hvs->planes[i]));
		hvs_write(hvs,variant->dlist_start+i*HVS_CHANNEL_WORDS*4U,HVS_CTL_END);
		hvs_write(hvs,HVS_DISPLIST(i),i*HVS_CHANNEL_WORDS);
	}
	if((r=irq_register(irq,vc4_hvs_irq,hvs,"vc4-hvs"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	hvs->irq=irq;
	irq_enable(irq);
	master->hvs=hvs;
	active_hvs=hvs;
	dev_info(
		dev,"%s compositor with %u channels on IRQ %u",
		variant->name,VC4_HVS_CHANNELS,irq
	);
	return 0;
}

static const vc4_hvs_variant bcm2835_hvs={
	.generation=VC4_GENERATION_4,
	.dlist_start=0x2000,
	.minimum_length=0x6000,
	.name="HVS4",
};
static const vc4_hvs_variant bcm2711_hvs={
	.generation=VC4_GENERATION_5,
	.dlist_start=0x4000,
	.minimum_length=0x8000,
	.name="HVS5",
};
static const vc4_hvs_variant bcm2712_hvs={
	.generation=VC4_GENERATION_6,
	.dlist_start=0x0000,
	.minimum_length=0x1a000,
	.name="HVS6",
};

static const of_match vc4_hvs_of_match[]={
	{"brcm,bcm2711-hvs",&bcm2711_hvs},
	{"brcm,bcm2712-hvs",&bcm2712_hvs},
	{"brcm,bcm2835-hvs",&bcm2835_hvs},
	{NULL,NULL},
};

static driver vc4_hvs_driver={
	.id="vc4-hvs",
	.name="Broadcom HVS compositor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(vc4_hvs),
	.probe=vc4_hvs_probe,
	.of=(of_match*)vc4_hvs_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(vc4_hvs_driver);
