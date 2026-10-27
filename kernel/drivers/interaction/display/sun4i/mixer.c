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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include"sun4i.h"

#define MIXER_GLOBAL_CTL 0x0000U
#define MIXER_GLOBAL_DBUFF 0x0008U
#define MIXER_GLOBAL_SIZE 0x000cU
#define SUN50I_MIXER_GLOBAL_SIZE 0x0008U
#define SUN50I_MIXER_GLOBAL_CLK 0x000cU
#define SUN50I_MIXER_GLOBAL_DBUFF 0x0010U
#define MIXER_SIZE(w,h) ((((uint32_t)(h)-1U)<<16)|((uint32_t)(w)-1U))
#define MIXER_COORD(x,y) (((uint32_t)(y)<<16)|(uint32_t)(x))
#define MIXER_PIPE_ENABLE(n) BIT(8U+(n))
#define MIXER_UI_ENABLE BIT(0)
#define MIXER_UI_ALPHA_PIXEL (0U<<1)
#define MIXER_UI_ALPHA_COMBINED (2U<<1)
#define MIXER_UI_FORMAT_ARGB8888 (0U<<8)
#define MIXER_UI_ALPHA(v) ((uint32_t)(v)<<24)

typedef enum sun8i_de_type{
	SUN8I_DE2,
	SUN8I_DE3,
	SUN8I_DE33,
}sun8i_de_type;

typedef struct sun8i_mixer_variant{
	sun8i_de_type type;
	unsigned vi_planes;
	unsigned ui_planes;
	uint64_t module_rate;
	const char*name;
	bool supported;
	uint8_t channel_map[4];
}sun8i_mixer_variant;

struct sun8i_mixer{
	device*dev;
	uint8_t*base;
	uint8_t*top_base;
	uint8_t*display_base;
	clk*bus;
	clk*mod;
	reset_control*reset;
	display_plane plane;
	dma_addr_t active_dma[3];
	size_t active_size[3];
	size_t active_count;
	sun4i_display*master;
	const sun8i_mixer_variant*variant;
};

static sun8i_mixer*active_mixer;

static inline __attribute__((unused)) uint32_t mixer_read(sun8i_mixer*m,unsigned offset){
	return mmio_read32(m->base+offset);
}

static inline void mixer_write(sun8i_mixer*m,unsigned offset,uint32_t value){
	mmio_write32(m->base+offset,value);
}

static unsigned mixer_blend_base(sun8i_mixer*m){
	return m->variant->type==SUN8I_DE3?0x0800U:0x1000U;
}

static uint8_t*mixer_blend_regs(sun8i_mixer*m){
	return m->variant->type==SUN8I_DE33?m->display_base:m->base;
}

static uint8_t*mixer_global_regs(sun8i_mixer*m){
	return m->variant->type==SUN8I_DE33?m->top_base:m->base;
}

static unsigned mixer_global_size_reg(sun8i_mixer*m){
	return m->variant->type==SUN8I_DE2?
		MIXER_GLOBAL_SIZE:SUN50I_MIXER_GLOBAL_SIZE;
}

static unsigned mixer_global_dbuff_reg(sun8i_mixer*m){
	return m->variant->type==SUN8I_DE2?
		MIXER_GLOBAL_DBUFF:SUN50I_MIXER_GLOBAL_DBUFF;
}

static unsigned mixer_ui_base(sun8i_mixer*m,unsigned channel){
	switch(m->variant->type){
		case SUN8I_DE2:return 0x2000U+channel*0x1000U;
		case SUN8I_DE3:return 0x1000U+channel*0x0800U;
		case SUN8I_DE33:return 0x1000U+channel*0x20000U;
		default:return 0;
	}
}

static unsigned mixer_channel(sun8i_mixer*m,unsigned logical){
	return m->variant->type==SUN8I_DE33?
		m->variant->channel_map[logical]:logical;
}

static void mixer_blend_write(sun8i_mixer*m,unsigned reg,uint32_t value){
	mmio_write32(mixer_blend_regs(m)+mixer_blend_base(m)+reg,value);
}

static void mixer_global_write(sun8i_mixer*m,unsigned reg,uint32_t value){
	mmio_write32(mixer_global_regs(m)+reg,value);
}

sun8i_mixer*sun8i_mixer_get(void){
	return active_mixer;
}

display_plane*sun8i_mixer_plane(sun8i_mixer*mixer){
	return mixer?&mixer->plane:NULL;
}

int sun8i_mixer_bind_crtc(sun8i_mixer*mixer,display_crtc*crtc){
	if(unlikely(!mixer||!crtc||crtc->pipeline!=mixer->plane.pipeline))RET(EINVAL);
	mixer->plane.possible_crtcs|=BIT(crtc->index);
	crtc->primary=&mixer->plane;
	return 0;
}

static int mixer_check(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	(void)plane;(void)crtc;
	if(unlikely(!mode||(!layers&&count)))RET(EINVAL);
	if(!plane||count>plane->max_layers)RET(ENOTSUP);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		bool invalid;
		if(!info->state.visible)continue;
		invalid=!layers[i].buffer||info->format!=FORMAT_BGRA8888||!info->width||!info->height;
		invalid|=info->stride<info->width*4||info->buffer_size<info->stride*info->height;
		invalid|=info->state.x<0||info->state.y<0;
		invalid|=(uint64_t)info->state.x+info->width>mode->hdisplay;
		invalid|=(uint64_t)info->state.y+info->height>mode->vdisplay;
		if(invalid)RET(ENOTSUP);
	}
	return 0;
}

static int mixer_commit(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	sun8i_mixer*m=plane?plane->private:NULL;
	dma_addr_t mapped[3]={UINT64_MAX,UINT64_MAX,UINT64_MAX};
	size_t mapped_size[3]={0};
	uint32_t pipe=0,route=0;
	size_t used=0;
	int r;
	if(unlikely(!m||!crtc||!mode))RET(EINVAL);
	if((r=mixer_check(plane,crtc,mode,layers,count))!=0)return r;
	mixer_global_write(m,mixer_global_size_reg(m),MIXER_SIZE(mode->hdisplay,mode->vdisplay));
	mixer_blend_write(m,0x8cU,MIXER_SIZE(mode->hdisplay,mode->vdisplay));
	mixer_blend_write(m,0xfcU,(mode->flags&DISPLAY_TIMING_INTERLACE)?BIT(1):0);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		dma_addr_t dma;
		uint32_t attr;
		unsigned channel;
		if(!info->state.visible)continue;
		if(used>=m->variant->ui_planes){
			r=ENOTSUP;
			goto fail_mapped;
		}
		channel=mixer_channel(m,m->variant->vi_planes+(unsigned)used);
		dma=dma_map_single(m->dev,(void*)layers[i].buffer,info->buffer_size,DMA_TO_DEVICE);
		if(dma==UINT64_MAX||dma>UINT32_MAX){
			r=EOVERFLOW;
			goto fail_mapped;
		}
		mapped[used]=dma,mapped_size[used]=info->buffer_size;
		attr=MIXER_UI_ENABLE|MIXER_UI_FORMAT_ARGB8888|
			MIXER_UI_ALPHA(info->state.opacity);
		attr|=(info->state.opaque||info->state.opacity==255)?
			MIXER_UI_ALPHA_PIXEL:MIXER_UI_ALPHA_COMBINED;
		mixer_write(m,mixer_ui_base(m,channel)+0x00U,attr);
		mixer_write(m,mixer_ui_base(m,channel)+0x04U,MIXER_SIZE(info->width,info->height));
		mixer_write(m,mixer_ui_base(m,channel)+0x08U,0);
		mixer_write(m,mixer_ui_base(m,channel)+0x0cU,(uint32_t)info->stride);
		mixer_write(m,mixer_ui_base(m,channel)+0x10U,(uint32_t)dma);
		mixer_write(m,mixer_ui_base(m,channel)+0x80U,0);
		mixer_write(m,mixer_ui_base(m,channel)+0x88U,MIXER_SIZE(info->width,info->height));
		mixer_blend_write(m,0x08U+0x10U*(unsigned)used,MIXER_SIZE(info->width,info->height));
		mixer_blend_write(m,0x0cU+0x10U*(unsigned)used,MIXER_COORD((uint32_t)info->state.x,(uint32_t)info->state.y));
		mixer_blend_write(m,0x90U+4U*(unsigned)used,0x03010301U);
		pipe|=MIXER_PIPE_ENABLE(used);
		route|=(uint32_t)(m->variant->vi_planes+used)<<(used*4U);
		used++;
	}
	for(size_t i=used;i<m->variant->ui_planes;i++)
		mixer_write(m,mixer_ui_base(m,mixer_channel(m,m->variant->vi_planes+(unsigned)i)),0);
	mixer_blend_write(m,0x80U,route);
	mixer_blend_write(m,0x84U,0);
	mixer_blend_write(m,0x00U,pipe|(used?0:BIT(0)));
	for(size_t i=0;i<m->active_count;i++)
		dma_unmap_single(m->dev,m->active_dma[i],m->active_size[i],DMA_TO_DEVICE);
	for(size_t i=0;i<used;i++)
		m->active_dma[i]=mapped[i],m->active_size[i]=mapped_size[i];
	m->active_count=used;
	return 0;
fail_mapped:
	for(size_t i=0;i<=used&&i<ARRAY_SIZE(mapped);i++)if(mapped[i]!=UINT64_MAX)
		dma_unmap_single(m->dev,mapped[i],mapped_size[i],DMA_TO_DEVICE);
	return r;
}

static void mixer_disable(display_plane*plane,display_crtc*crtc){
	sun8i_mixer*m=plane?plane->private:NULL;
	(void)crtc;
	if(!m)return;
	for(unsigned i=0;i<m->variant->ui_planes;i++)
		mixer_write(m,mixer_ui_base(m,mixer_channel(m,m->variant->vi_planes+i)),0);
	mixer_blend_write(m,0x00U,BIT(0));
	if(m->variant->type!=SUN8I_DE33)
		mixer_global_write(m,mixer_global_dbuff_reg(m),1);
	for(size_t i=0;i<m->active_count;i++)
		dma_unmap_single(m->dev,m->active_dma[i],m->active_size[i],DMA_TO_DEVICE);
	m->active_count=0;
}

int sun8i_mixer_flush(sun8i_mixer*mixer,const display_timing*mode){
	if(unlikely(!mixer||!mode))RET(EINVAL);
	if(mixer->variant->type!=SUN8I_DE33)
		mixer_global_write(mixer,mixer_global_dbuff_reg(mixer),1);
	return 0;
}

static const display_plane_ops mixer_plane_ops={
	.check=mixer_check,
	.commit=mixer_commit,
	.disable=mixer_disable,
};

static int sun8i_mixer_probe(device*dev){
	const sun8i_mixer_variant*variant;
	sun8i_mixer*m;
	sun4i_display*master;
	int r;
	bool invalid=!dev||!(m=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x3000;
	if(unlikely(invalid))RET(ENODEV);
	if(!variant->supported||!variant->ui_planes)RET(ENOTSUP);
	if(!(master=sun4i_display_get()))RET(EPROBE_DEFER);
	if(active_mixer&&active_mixer!=m)RET(EBUSY);
	m->dev=dev,m->base=(uint8_t*)(uintptr_t)dev->res->base;
	m->master=master,m->variant=variant;
	if(variant->type==SUN8I_DE33){
		device_mem*top=dev->res->next;
		device_mem*display=top?top->next:NULL;
		if(!top||top->length<0x40||!display||display->length<0x20000)
			RET(ENODEV);
		m->top_base=(uint8_t*)(uintptr_t)top->base;
		m->display_base=(uint8_t*)(uintptr_t)display->base;
	}
	m->bus=clk_get(dev,"bus"),m->mod=clk_get(dev,"mod");
	if(!m->bus||!m->mod)RET(errno?:EPROBE_DEFER);
	m->reset=reset_control_get(dev,NULL);
	if(!m->reset)RET(errno?:EPROBE_DEFER);
	if((r=reset_control_deassert(m->reset))!=0)return r;
	if((r=clk_prepare_enable(m->bus))!=0)return r;
	if((r=clk_prepare_enable(m->mod))!=0)return r;
	if(variant->module_rate)(void)clk_set_rate(m->mod,variant->module_rate);
	mixer_global_write(m,MIXER_GLOBAL_CTL,BIT(0));
	if(variant->type==SUN8I_DE33)
		mixer_global_write(m,SUN50I_MIXER_GLOBAL_CLK,1);
	mixer_blend_write(m,0x88U,0xff000000U);
	mixer_blend_write(m,0x00U,BIT(0));
	for(unsigned i=0;i<4;i++)
		mixer_blend_write(m,0x90U+4U*i,0x03010301U);
	m->plane=(display_plane){
		.dev=dev,
		.name="sun8i-ui-planes",
		.ops=&mixer_plane_ops,
		.type=DISPLAY_PLANE_PRIMARY,
		.max_layers=variant->ui_planes,
		.private=m,
	};
	if((r=display_plane_register(&master->pipeline,&m->plane))!=0)return r;
	master->mixer=m,active_mixer=m;
	dev_info(dev,"%s mixer with %u UI planes",variant->name,variant->ui_planes);
	return 0;
}

#define MIXER_VARIANT(_name,_type,_vi,_ui,_rate,_supported) \
	static const sun8i_mixer_variant _name={ \
		.type=(_type),\
		.vi_planes=(_vi),\
		.ui_planes=(_ui),\
		.module_rate=(_rate),\
		.name=#_name,\
		.supported=(_supported), \
	}

MIXER_VARIANT(a83t_mixer0,SUN8I_DE2,1,3,0,true);
MIXER_VARIANT(a83t_mixer1,SUN8I_DE2,1,1,0,true);
MIXER_VARIANT(h3_mixer0,SUN8I_DE2,1,3,432000000,true);
MIXER_VARIANT(r40_mixer0,SUN8I_DE2,1,3,297000000,true);
MIXER_VARIANT(r40_mixer1,SUN8I_DE2,1,1,297000000,true);
MIXER_VARIANT(v3s_mixer,SUN8I_DE2,2,1,150000000,true);
MIXER_VARIANT(d1_mixer0,SUN8I_DE2,1,1,297000000,true);
MIXER_VARIANT(d1_mixer1,SUN8I_DE2,1,0,297000000,false);
MIXER_VARIANT(a64_mixer0,SUN8I_DE2,1,3,297000000,true);
MIXER_VARIANT(a64_mixer1,SUN8I_DE2,1,1,297000000,true);
MIXER_VARIANT(h6_mixer0,SUN8I_DE3,1,3,600000000,true);
static const sun8i_mixer_variant h616_mixer0={
	.type=SUN8I_DE33,
	.vi_planes=1,
	.ui_planes=3,
	.module_rate=600000000,
	.name="h616_mixer0",
	.supported=true,
	.channel_map={0,6,7,8},
};

#undef MIXER_VARIANT

static const of_match sun8i_mixer_of_match[]={
	{"allwinner,sun8i-a83t-de2-mixer-0",&a83t_mixer0},
	{"allwinner,sun8i-a83t-de2-mixer-1",&a83t_mixer1},
	{"allwinner,sun8i-h3-de2-mixer-0",&h3_mixer0},
	{"allwinner,sun8i-r40-de2-mixer-0",&r40_mixer0},
	{"allwinner,sun8i-r40-de2-mixer-1",&r40_mixer1},
	{"allwinner,sun8i-v3s-de2-mixer",&v3s_mixer},
	{"allwinner,sun20i-d1-de2-mixer-0",&d1_mixer0},
	{"allwinner,sun20i-d1-de2-mixer-1",&d1_mixer1},
	{"allwinner,sun50i-a64-de2-mixer-0",&a64_mixer0},
	{"allwinner,sun50i-a64-de2-mixer-1",&a64_mixer1},
	{"allwinner,sun50i-h6-de3-mixer-0",&h6_mixer0},
	{"allwinner,sun50i-h616-de33-mixer-0",&h616_mixer0},
	{NULL,NULL},
};

static driver sun8i_mixer_driver={
	.id="sun8i-mixer",
	.name="Allwinner DE2 mixer",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun8i_mixer),
	.probe=sun8i_mixer_probe,
	.of=(of_match*)sun8i_mixer_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sun8i_mixer_driver);
