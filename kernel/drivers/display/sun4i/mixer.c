/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner DE2 mixer, adapted from Linux sun8i_mixer.c/ui_layer.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include<kernel/driver/clock.h>
#include<kernel/reset.h>
#include"sun4i.h"

#define DE2_BLD_BASE 0x1000U
#define DE2_CH_BASE  0x2000U
#define DE2_CH_SIZE  0x1000U
#define MIXER_GLOBAL_CTL 0x0000U
#define MIXER_GLOBAL_DBUFF 0x0008U
#define MIXER_GLOBAL_SIZE 0x000cU
#define MIXER_BLEND_PIPE_CTL (DE2_BLD_BASE+0x00U)
#define MIXER_BLEND_INSIZE(n) (DE2_BLD_BASE+0x08U+0x10U*(n))
#define MIXER_BLEND_COORD(n) (DE2_BLD_BASE+0x0cU+0x10U*(n))
#define MIXER_BLEND_ROUTE (DE2_BLD_BASE+0x80U)
#define MIXER_BLEND_PREMULTIPLY (DE2_BLD_BASE+0x84U)
#define MIXER_BLEND_BKCOLOR (DE2_BLD_BASE+0x88U)
#define MIXER_BLEND_OUTSIZE (DE2_BLD_BASE+0x8cU)
#define MIXER_BLEND_MODE(n) (DE2_BLD_BASE+0x90U+4U*(n))
#define MIXER_BLEND_OUTCTL (DE2_BLD_BASE+0xfcU)
#define MIXER_UI_BASE(n) (DE2_CH_BASE+DE2_CH_SIZE*(1U+(n)))
#define MIXER_UI_ATTR(n) (MIXER_UI_BASE(n)+0x00U)
#define MIXER_UI_SIZE(n) (MIXER_UI_BASE(n)+0x04U)
#define MIXER_UI_COORD(n) (MIXER_UI_BASE(n)+0x08U)
#define MIXER_UI_PITCH(n) (MIXER_UI_BASE(n)+0x0cU)
#define MIXER_UI_ADDR(n) (MIXER_UI_BASE(n)+0x10U)
#define MIXER_UI_HIGH_ADDR(n) (MIXER_UI_BASE(n)+0x80U)
#define MIXER_UI_OVL_SIZE(n) (MIXER_UI_BASE(n)+0x88U)
#define MIXER_SIZE(w,h) ((((uint32_t)(h)-1U)<<16)|((uint32_t)(w)-1U))
#define MIXER_COORD(x,y) (((uint32_t)(y)<<16)|(uint32_t)(x))
#define MIXER_PIPE_ENABLE(n) BIT(8U+(n))
#define MIXER_UI_ENABLE BIT(0)
#define MIXER_UI_ALPHA_PIXEL (0U<<1)
#define MIXER_UI_ALPHA_COMBINED (2U<<1)
#define MIXER_UI_FORMAT_ARGB8888 (0U<<8)
#define MIXER_UI_ALPHA(v) ((uint32_t)(v)<<24)

struct sun8i_mixer{
	device*dev;
	uint8_t*base;
	clk*bus,*mod;
	reset_control*reset;
	drm_plane plane;
	dma_addr_t active_dma[3];
	size_t active_size[3];
	size_t active_count;
	sun4i_drm*master;
};

static sun8i_mixer*active_mixer;

static inline uint32_t mixer_read(sun8i_mixer*m,unsigned offset){
	return mmio_read32(m->base+offset);
}

static inline void mixer_write(sun8i_mixer*m,unsigned offset,uint32_t value){
	mmio_write32(m->base+offset,value);
}

sun8i_mixer*sun8i_mixer_get(void){return active_mixer;}
drm_plane*sun8i_mixer_plane(sun8i_mixer*mixer){return mixer?&mixer->plane:NULL;}

int sun8i_mixer_bind_crtc(sun8i_mixer*mixer,drm_crtc*crtc){
	if(unlikely(!mixer||!crtc||crtc->drm!=mixer->plane.drm))RET(EINVAL);
	mixer->plane.possible_crtcs|=BIT(crtc->index);
	crtc->primary=&mixer->plane;
	return 0;
}

static int mixer_check(drm_plane*plane,drm_crtc*crtc,const drm_mode*mode,
	const display_layer_view*layers,size_t count
){
	(void)plane;(void)crtc;
	if(unlikely(!mode||(!layers&&count)))RET(EINVAL);
	if(count>3)RET(ENOTSUP);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		if(!info->state.visible)continue;
		if(!layers[i].buffer||info->format!=FORMAT_BGRA8888||
		   info->width==0||info->height==0||info->stride<info->width*4||
		   info->buffer_size<info->stride*info->height||info->state.x<0||
		   info->state.y<0||(uint64_t)info->state.x+info->width>mode->hdisplay||
		   (uint64_t)info->state.y+info->height>mode->vdisplay)RET(ENOTSUP);
	}
	return 0;
}

static int mixer_commit(drm_plane*plane,drm_crtc*crtc,const drm_mode*mode,
	const display_layer_view*layers,size_t count
){
	sun8i_mixer*m=plane?plane->private:NULL;
	dma_addr_t mapped[3]={UINT64_MAX,UINT64_MAX,UINT64_MAX};
	size_t mapped_size[3]={0};
	uint32_t pipe=0,route=0;
	size_t used=0;
	int r;
	if(unlikely(!m||!crtc||!mode))RET(EINVAL);
	if((r=mixer_check(plane,crtc,mode,layers,count))!=0)return r;
	mixer_write(m,MIXER_GLOBAL_SIZE,MIXER_SIZE(mode->hdisplay,mode->vdisplay));
	mixer_write(m,MIXER_BLEND_OUTSIZE,MIXER_SIZE(mode->hdisplay,mode->vdisplay));
	mixer_write(m,MIXER_BLEND_OUTCTL,(mode->flags&DRM_MODE_INTERLACE)?BIT(1):0);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		dma_addr_t dma;
		uint32_t attr;
		if(!info->state.visible)continue;
		if(used>=3){r=ENOTSUP;goto fail_mapped;}
		dma=dma_map_single(m->dev,(void*)layers[i].buffer,
			info->buffer_size,DMA_TO_DEVICE);
		if(dma==UINT64_MAX||dma>UINT32_MAX){r=EOVERFLOW;goto fail_mapped;}
		mapped[used]=dma,mapped_size[used]=info->buffer_size;
		attr=MIXER_UI_ENABLE|MIXER_UI_FORMAT_ARGB8888|
			MIXER_UI_ALPHA(info->state.opacity);
		attr|=(info->state.opaque||info->state.opacity==255)?
			MIXER_UI_ALPHA_PIXEL:MIXER_UI_ALPHA_COMBINED;
		mixer_write(m,MIXER_UI_ATTR(used),attr);
		mixer_write(m,MIXER_UI_SIZE(used),MIXER_SIZE(info->width,info->height));
		mixer_write(m,MIXER_UI_COORD(used),0);
		mixer_write(m,MIXER_UI_PITCH(used),(uint32_t)info->stride);
		mixer_write(m,MIXER_UI_ADDR(used),(uint32_t)dma);
		mixer_write(m,MIXER_UI_HIGH_ADDR(used),0);
		mixer_write(m,MIXER_UI_OVL_SIZE(used),MIXER_SIZE(info->width,info->height));
		mixer_write(m,MIXER_BLEND_INSIZE(used),MIXER_SIZE(info->width,info->height));
		mixer_write(m,MIXER_BLEND_COORD(used),MIXER_COORD(
			(uint32_t)info->state.x,(uint32_t)info->state.y));
		mixer_write(m,MIXER_BLEND_MODE(used),0x03010301U);
		pipe|=MIXER_PIPE_ENABLE(used);
		route|=(uint32_t)(1U+used)<<(used*4U);
		used++;
	}
	for(size_t i=used;i<3;i++)mixer_write(m,MIXER_UI_ATTR(i),0);
	mixer_write(m,MIXER_BLEND_ROUTE,route);
	mixer_write(m,MIXER_BLEND_PREMULTIPLY,0);
	mixer_write(m,MIXER_BLEND_PIPE_CTL,pipe|(used?0:BIT(0)));
	for(size_t i=0;i<m->active_count;i++)dma_unmap_single(
		m->dev,m->active_dma[i],m->active_size[i],DMA_TO_DEVICE
	);
	for(size_t i=0;i<used;i++)
		m->active_dma[i]=mapped[i],m->active_size[i]=mapped_size[i];
	m->active_count=used;
	return 0;
fail_mapped:
	for(size_t i=0;i<=used&&i<ARRAYLEN(mapped);i++)if(mapped[i]!=UINT64_MAX)
		dma_unmap_single(m->dev,mapped[i],mapped_size[i],DMA_TO_DEVICE);
	return r;
}

static void mixer_disable(drm_plane*plane,drm_crtc*crtc){
	sun8i_mixer*m=plane?plane->private:NULL;
	(void)crtc;
	if(!m)return;
	for(unsigned i=0;i<3;i++)mixer_write(m,MIXER_UI_ATTR(i),0);
	mixer_write(m,MIXER_BLEND_PIPE_CTL,BIT(0));
	mixer_write(m,MIXER_GLOBAL_DBUFF,1);
	for(size_t i=0;i<m->active_count;i++)dma_unmap_single(
		m->dev,m->active_dma[i],m->active_size[i],DMA_TO_DEVICE
	);
	m->active_count=0;
}

int sun8i_mixer_flush(sun8i_mixer*mixer,const drm_mode*mode){
	if(unlikely(!mixer||!mode))RET(EINVAL);
	mixer_write(mixer,MIXER_GLOBAL_DBUFF,1);
	return 0;
}

static const drm_plane_ops mixer_plane_ops={
	.check=mixer_check,.commit=mixer_commit,.disable=mixer_disable,
};

static int sun8i_mixer_probe(device*dev){
	sun8i_mixer*m;
	sun4i_drm*master;
	int r;
	if(unlikely(!dev||!(m=dev->data)||!dev->res||dev->res->length<0x10000))
		RET(ENODEV);
	if(!(master=sun4i_drm_get()))RET(EPROBE_DEFER);
	if(active_mixer&&active_mixer!=m)RET(EBUSY);
	m->dev=dev,m->base=(uint8_t*)(uintptr_t)dev->res->base,m->master=master;
	m->bus=clk_get(dev,"bus"),m->mod=clk_get(dev,"mod");
	if(!m->bus||!m->mod)RET(errno?:EPROBE_DEFER);
	m->reset=reset_control_get(dev,NULL);
	if(!m->reset)RET(errno?:EPROBE_DEFER);
	if((r=reset_control_deassert(m->reset))!=0)return r;
	if((r=clk_prepare_enable(m->bus))!=0)return r;
	if((r=clk_prepare_enable(m->mod))!=0)return r;
	(void)clk_set_rate(m->mod,432000000);
	mixer_write(m,MIXER_GLOBAL_CTL,BIT(0));
	mixer_write(m,MIXER_BLEND_BKCOLOR,0xff000000U);
	mixer_write(m,MIXER_BLEND_PIPE_CTL,BIT(0));
	for(unsigned i=0;i<4;i++)mixer_write(m,MIXER_BLEND_MODE(i),0x03010301U);
	m->plane=(drm_plane){.dev=dev,.name="sun8i-ui-planes",
		.ops=&mixer_plane_ops,.type=DRM_PLANE_PRIMARY,.max_layers=3,.private=m};
	if((r=drm_plane_register(&master->drm,&m->plane))!=0)return r;
	master->mixer=m,active_mixer=m;
	dev_info(dev,"DE2 mixer with three UI planes");
	return 0;
}

static const of_match sun8i_mixer_of_match[]={
	{"allwinner,sun8i-h3-de2-mixer-0",NULL},
	{NULL,NULL},
};

static driver sun8i_mixer_driver={
	.id="sun8i-mixer",.name="Allwinner DE2 mixer",.type=DRIVER_GENERIC,
	.data_size=sizeof(sun8i_mixer),.probe=sun8i_mixer_probe,
	.of=(of_match*)sun8i_mixer_of_match,
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(sun8i_mixer_driver);
