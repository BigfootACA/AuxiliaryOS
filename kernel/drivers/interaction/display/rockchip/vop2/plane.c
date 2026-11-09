/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop2"
#include"rockchip-vop2.h"
#include<stdlib.h>

static bool vop2_regions_overlap(const display_layer_info*a,const display_layer_info*b){
	uint64_t ar=(uint64_t)a->state.x+a->width;
	uint64_t ab=(uint64_t)a->state.y+a->height;
	uint64_t br=(uint64_t)b->state.x+b->width;
	uint64_t bb=(uint64_t)b->state.y+b->height;
	return (uint64_t)a->state.x<br&&(uint64_t)b->state.x<ar&&(uint64_t)a->state.y<bb&&(uint64_t)b->state.y<ab;
}

static int vop2_plane_check(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	rockchip_vop2_plane*p=plane?plane->private:NULL;
	if(unlikely(!p||!p->vop||!crtc||!mode||(!layers&&count)||count>VOP2_MAX_REGIONS))RET(EINVAL);
	if(crtc!=&p->vop->vps[p->vp_id].crtc)RET(EINVAL);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		size_t required_stride;
		size_t required_buffer;
		bool invalid;
		if(!info->state.visible)continue;
		invalid=!layers[i].buffer||info->format!=FORMAT_BGRA8888||info->width<4U||info->height<4U;
		invalid|=info->width>SIZE_MAX/4U||(info->stride&3U);
		if(invalid)RET(ENOTSUP);
		required_stride=info->width*4U;
		if(info->stride<required_stride||info->height>SIZE_MAX/info->stride)RET(ENOTSUP);
		required_buffer=info->stride*info->height;
		invalid=info->buffer_size<required_buffer||info->state.x<0||info->state.y<0||!info->state.opaque;
		invalid|=info->state.opacity!=255U||(uint64_t)info->state.x+info->width>mode->hdisplay;
		invalid|=(uint64_t)info->state.y+info->height>mode->vdisplay;
		if(invalid)RET(ENOTSUP);
		for(size_t j=0;j<i;j++)
			if(layers[j].info.state.visible&&vop2_regions_overlap(info,&layers[j].info))RET(ENOTSUP);
	}
	return 0;
}

static void vop2_frame_free(rockchip_vop2_plane*p,vop2_dma_frame*frame){
	for(size_t i=0;i<frame->count;i++)
		dma_unmap_single(p->vop->dev,frame->dma[i],frame->size[i],DMA_TO_DEVICE);
	free(frame);
}

static void vop2_retire_work(work_struct*work){
	rockchip_vop2_plane*p=container_of(work,rockchip_vop2_plane,retire_work);
	rockchip_vop2_vp*vp=&p->vop->vps[p->vp_id];
	vop2_dma_frame*ready=NULL,**entry;
	uintn_t flags=spinlock_lock_irqsave(&p->vop->reg_lock);
	for(entry=&p->retired;*entry;){
		vop2_dma_frame*frame=*entry;
		if(!vp->stopped&&frame->retire_after>vp->frame){entry=&frame->next;continue;}
		*entry=frame->next;frame->next=ready;ready=frame;
	}
	spinlock_unlock_irqrestore(&p->vop->reg_lock,flags);
	while(ready){vop2_dma_frame*frame=ready;ready=frame->next;vop2_frame_free(p,frame);}
}

void vop2_plane_init_mappings(rockchip_vop2_plane*p){
	INIT_WORK(&p->retire_work,vop2_retire_work);
}

/* reg_lock also serializes CFG_DONE and the frame-start IRQ. */
void vop2_plane_retire_locked(rockchip_vop2_plane*p){
	if(!p->active)return;
	/* One FS may already be pending when CFG_DONE is written. */
	p->active->retire_after=p->vop->vps[p->vp_id].frame+2;
	p->active->next=p->retired;p->retired=p->active;p->active=NULL;
}

/* Only after IRQ synchronization and clock shutdown (or a quiescent test). */
void vop2_plane_release_mappings(rockchip_vop2_plane*p){
	if(!p||!p->vop)return;
	if(p->retire_work.func)(void)cancel_work_sync(&p->retire_work);
	if(p->active)vop2_frame_free(p,p->active),p->active=NULL;
	while(p->retired){
		vop2_dma_frame*frame=p->retired;p->retired=frame->next;
		vop2_frame_free(p,frame);
	}
}

static int vop2_plane_commit(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,const display_layer_view*layers,size_t count
){
	rockchip_vop2_plane*p=plane?plane->private:NULL;
	vop2_dma_frame*frame;
	size_t used=0;
	size_t region=0;
	uint32_t base;
	uint32_t ctrl1;
	uintn_t flags;
	int r;
	if(unlikely(!p||!p->vop))RET(EINVAL);
	if((r=vop2_plane_check(plane,crtc,mode,layers,count))!=0)return r;
	if(!(frame=zalloc(sizeof(*frame))))RET(ENOMEM);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		if(!info->state.visible)continue;
		frame->dma[used]=dma_map_single(p->vop->dev,(void*)layers[i].buffer,info->buffer_size,DMA_TO_DEVICE);
		frame->size[used]=info->buffer_size;
		if(frame->dma[used]==UINT64_MAX){
			r=ENOMEM;
			goto fail;
		}
		if(frame->dma[used]>UINT32_MAX){
			dma_unmap_single(p->vop->dev,frame->dma[used],frame->size[used],DMA_TO_DEVICE);
			r=EOVERFLOW;
			goto fail;
		}
		used++;
	}
	base=p->window_base;
	flags=spinlock_lock_irqsave(&p->vop->reg_lock);
	for(size_t i=0;i<VOP2_MAX_REGIONS;i++)vop2_write(p->vop,base+VOP2_SMART_REGION_CTRL(i),0);
	vop2_write(p->vop,base+VOP2_SMART_CTRL0,0);
	ctrl1=vop2_read(p->vop,base+VOP2_SMART_CTRL1);
	ctrl1&=~(VOP2_GENMASK(8,4)|VOP2_GENMASK(16,12)|BIT(31));
	ctrl1|=VOP2_FIELD_PREP(VOP2_GENMASK(8,4),p->vop->variant->axi_yrgb[p->vp_id]);
	ctrl1|=VOP2_FIELD_PREP(VOP2_GENMASK(16,12),p->vop->variant->axi_uv[p->vp_id]);
	vop2_write(p->vop,base+VOP2_SMART_CTRL1,ctrl1);
	vop2_update(p->vop,base+VOP2_SMART_AXI_CTRL,BIT(1),p->vop->variant->axi_bus[p->vp_id]?BIT(1):0);
	for(size_t i=0;i<count;i++){
		const display_layer_info*info=&layers[i].info;
		uint32_t size;
		uint32_t pos;
		if(!info->state.visible)continue;
		size=((uint32_t)info->height-1U)<<16|((uint32_t)info->width-1U);
		pos=(uint32_t)info->state.y<<16|(uint32_t)info->state.x;
		vop2_write(p->vop,base+VOP2_SMART_REGION_MST(region),(uint32_t)frame->dma[region]);
		vop2_write(p->vop,base+VOP2_SMART_REGION_VIR(region),(uint32_t)(info->stride/4U));
		vop2_write(p->vop,base+VOP2_SMART_REGION_ACT(region),size);
		vop2_write(p->vop,base+VOP2_SMART_REGION_DSP(region),size);
		vop2_write(p->vop,base+VOP2_SMART_REGION_ST(region),pos);
		vop2_write(p->vop,base+VOP2_SMART_REGION_SCL(region),0);
		vop2_write(p->vop,base+VOP2_SMART_REGION_SCL_FAC(region),0);
		vop2_write(p->vop,base+VOP2_SMART_REGION_CTRL(region),BIT(0));
		region++;
	}
	vop2_plane_retire_locked(p);
	frame->count=used;p->active=frame;
	vop2_cfg_done(p->vop,p->vp_id);
	spinlock_unlock_irqrestore(&p->vop->reg_lock,flags);
	return 0;
fail:
	frame->count=used;vop2_frame_free(p,frame);
	return r;
}

static void vop2_plane_disable(display_plane*plane,display_crtc*crtc){
	rockchip_vop2_plane*p=plane?plane->private:NULL;
	uintn_t flags;
	(void)crtc;
	if(!p||!p->vop)return;
	flags=spinlock_lock_irqsave(&p->vop->reg_lock);
	for(size_t i=0;i<VOP2_MAX_REGIONS;i++)vop2_write(p->vop,p->window_base+VOP2_SMART_REGION_CTRL(i),0);
	vop2_plane_retire_locked(p);
	vop2_cfg_done(p->vop,p->vp_id);
	spinlock_unlock_irqrestore(&p->vop->reg_lock,flags);
}

static int vop2_plane_disable_checked(display_plane*plane,display_crtc*crtc){
	rockchip_vop2_plane*p=plane?plane->private:NULL;
	if(!p||!p->vop)return EINVAL;
	rockchip_vop2_vp*vp=&p->vop->vps[p->vp_id];
	if(vp->clock_on&&!vp->stopped)return EBUSY;
	vop2_plane_disable(plane,crtc);
	return 0;
}

const display_plane_ops vop2_plane_ops={
	.check=vop2_plane_check,
	.commit=vop2_plane_commit,
	.disable=vop2_plane_disable,
	.disable_checked=vop2_plane_disable_checked,
};
