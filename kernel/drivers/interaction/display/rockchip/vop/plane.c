/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop"
#include"rockchip-vop.h"

static bool vop_regions_overlap(const display_layer_info*a,const display_layer_info*b){
	uint64_t ar=(uint64_t)a->state.x+a->width;
	uint64_t ab=(uint64_t)a->state.y+a->height;
	uint64_t br=(uint64_t)b->state.x+b->width;
	uint64_t bb=(uint64_t)b->state.y+b->height;
	return (uint64_t)a->state.x<br&&(uint64_t)b->state.x<ar&&(uint64_t)a->state.y<bb&&(uint64_t)b->state.y<ab;
}

static int vop_plane_check(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	rockchip_vop_plane*p=plane?plane->private:NULL;
	size_t visible=0;
	if(unlikely(!p||!p->vop||!crtc||!mode||(!layers&&count)||count>p->vop->variant->windows||crtc!=&p->vop->crtc))RET(EINVAL);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		size_t required;
		bool invalid;
		if(!info->state.visible)continue;
		invalid=++visible>p->vop->variant->windows||!layers[i].buffer||
			info->format!=FORMAT_BGRA8888||!info->width||!info->height||
			info->width>4096U||info->height>4096U||info->stride<info->width*4U||
			(info->stride&3U)||info->stride/4U>0x1fffU||info->height>SIZE_MAX/info->stride;
		if(invalid)RET(ENOTSUP);
		required=info->stride*info->height;
		invalid=required>info->buffer_size||!info->state.opaque||
			info->state.opacity!=255U||info->state.x<0||info->state.y<0||
			(uint64_t)info->state.x+info->width>mode->hdisplay||
			(uint64_t)info->state.y+info->height>mode->vdisplay;
		if(invalid)RET(ENOTSUP);
		for(size_t j=0;j<i;j++)
			if(layers[j].info.state.visible&&vop_regions_overlap(info,&layers[j].info))RET(ENOTSUP);
	}
	return 0;
}

static void vop_unmap_entries(rockchip_vop*vop,dma_addr_t*addresses,size_t*sizes,size_t*count){
	while(*count){
		size_t i=--*count;
		dma_unmap_single(vop->dev,addresses[i],sizes[i],DMA_TO_DEVICE);
		addresses[i]=UINT64_MAX;
		sizes[i]=0;
	}
}

static void vop_release_retired(rockchip_vop_plane*p,bool force){
	if(!p||!p->retired_count)return;
	if(!force&&p->vop->crtc.enabled&&display_crtc_vblank_count(&p->vop->crtc)<p->retire_vblank)return;
	vop_unmap_entries(p->vop,p->retired_dma,p->retired_size,&p->retired_count);
	p->retire_vblank=0;
}

static void vop_window_write(rockchip_vop*vop,const rockchip_vop_window*window,const rockchip_vop_reg*field,uint32_t value){
	rockchip_vop_reg absolute=*field;
	absolute.offset+=window->base;
	vop_field_write(vop,&absolute,value);
}

void vop_unmap_all(rockchip_vop*vop){
	rockchip_vop_plane*p=&vop->primary;
	vop_unmap_entries(vop,p->active_dma,p->active_size,&p->active_count);
	vop_release_retired(p,true);
}

static void vop_disable_window(rockchip_vop*vop,unsigned index){
	const rockchip_vop_window*window=&vop->variant->window_data[index];
	vop_window_write(vop,window,&window->enable,0);
	vop_window_write(vop,window,&window->gate,1);
}

void vop_disable_windows(rockchip_vop*vop){
	for(unsigned i=0;i<vop->variant->windows;i++)vop_disable_window(vop,i);
}

static void vop_program_window(
	rockchip_vop*vop,unsigned index,const display_layer_info*info,dma_addr_t dma,const display_timing*mode
){
	const rockchip_vop_window*window=&vop->variant->window_data[index];
	uint32_t size=((uint32_t)info->height-1U)<<16|((uint32_t)info->width-1U);
	uint32_t start=((uint32_t)info->state.y+mode->vtotal-mode->vsync_start)<<16|
		((uint32_t)info->state.x+mode->htotal-mode->hsync_start);
	unsigned channel=index*2U+1U;
	vop_window_write(vop,window,&window->gate,0);
	vop_window_write(vop,window,&window->format,0);
	vop_window_write(vop,window,&window->rb_swap,0);
	vop_window_write(vop,window,&window->act_info,size);
	vop_window_write(vop,window,&window->dsp_info,size);
	vop_window_write(vop,window,&window->dsp_st,start);
	vop_window_write(vop,window,&window->yrgb_mst,(uint32_t)dma);
	vop_window_write(vop,window,&window->yrgb_vir,(uint32_t)(info->stride/4U));
	vop_window_write(vop,window,&window->scale_yrgb,0x10001000U);
	vop_window_write(vop,window,&window->channel,(channel+1U)<<4|channel);
	vop_window_write(vop,window,&window->enable,1);
}

static int vop_plane_commit(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	rockchip_vop_plane*p=plane?plane->private:NULL;
	dma_addr_t mapped[RK_VOP_MAX_WINDOWS];
	size_t mapped_size[RK_VOP_MAX_WINDOWS];
	size_t used=0;
	uintn_t flags;
	int r;
	if(unlikely(!p))RET(EINVAL);
	if((r=vop_plane_check(plane,crtc,mode,layers,count))!=0)return r;
	vop_release_retired(p,false);
	if(p->retired_count+p->active_count>RK_VOP_MAX_RETIRED)RET(EBUSY);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		if(!info->state.visible)continue;
		mapped[used]=dma_map_single(p->vop->dev,(void*)layers[i].buffer,info->buffer_size,DMA_TO_DEVICE);
		mapped_size[used]=info->buffer_size;
		if(mapped[used]==UINT64_MAX||mapped[used]>UINT32_MAX){
			if(mapped[used]!=UINT64_MAX)dma_unmap_single(p->vop->dev,mapped[used],mapped_size[used],DMA_TO_DEVICE);
			r=EOVERFLOW;
			goto fail;
		}
		used++;
	}
	flags=spinlock_lock_irqsave(&p->vop->reg_lock);
	vop_disable_windows(p->vop);
	used=0;
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		if(!info->state.visible)continue;
		vop_program_window(p->vop,(unsigned)used,info,mapped[used],mode);
		used++;
	}
	vop_cfg_done(p->vop);
	spinlock_unlock_irqrestore(&p->vop->reg_lock,flags);
	if(p->active_count){
		for(size_t i=0;i<p->active_count;i++){
			p->retired_dma[p->retired_count+i]=p->active_dma[i];
			p->retired_size[p->retired_count+i]=p->active_size[i];
		}
		p->retired_count+=p->active_count;
		p->retire_vblank=display_crtc_vblank_count(&p->vop->crtc)+1U;
	}
	for(size_t i=0;i<used;i++){
		p->active_dma[i]=mapped[i];
		p->active_size[i]=mapped_size[i];
	}
	p->active_count=used;
	return 0;
fail:
	while(used--)
		dma_unmap_single(p->vop->dev,mapped[used],mapped_size[used],DMA_TO_DEVICE);
	return r;
}

static void vop_plane_disable(display_plane*plane,display_crtc*crtc){
	rockchip_vop_plane*p=plane?plane->private:NULL;
	uintn_t flags;
	(void)crtc;
	if(!p)return;
	vop_release_retired(p,false);
	flags=spinlock_lock_irqsave(&p->vop->reg_lock);
	vop_disable_windows(p->vop);
	vop_cfg_done(p->vop);
	spinlock_unlock_irqrestore(&p->vop->reg_lock,flags);
	if(p->active_count&&p->retired_count+p->active_count<=RK_VOP_MAX_RETIRED){
		for(size_t i=0;i<p->active_count;i++){
			p->retired_dma[p->retired_count+i]=p->active_dma[i];
			p->retired_size[p->retired_count+i]=p->active_size[i];
		}
		p->retired_count+=p->active_count;
		p->active_count=0;
		p->retire_vblank=display_crtc_vblank_count(&p->vop->crtc)+1U;
	}
}

const display_plane_ops vop_plane_ops={
	.check=vop_plane_check,
	.commit=vop_plane_commit,
	.disable=vop_plane_disable,
};
