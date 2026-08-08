/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/drm.h>
#include<kernel/log.h>

const drm_mode drm_default_modes[]={
	{.id=0,.clock_khz=25175,.hdisplay=640,.hsync_start=656,
	 .hsync_end=752,.htotal=800,.vdisplay=480,.vsync_start=490,
	 .vsync_end=492,.vtotal=525,.flags=DRM_MODE_NHSYNC|DRM_MODE_NVSYNC},
	{.id=1,.clock_khz=40000,.hdisplay=800,.hsync_start=840,
	 .hsync_end=968,.htotal=1056,.vdisplay=600,.vsync_start=601,
	 .vsync_end=605,.vtotal=628,.flags=DRM_MODE_PHSYNC|DRM_MODE_PVSYNC},
	{.id=2,.clock_khz=65000,.hdisplay=1024,.hsync_start=1048,
	 .hsync_end=1184,.htotal=1344,.vdisplay=768,.vsync_start=771,
	 .vsync_end=777,.vtotal=806,
	 .flags=DRM_MODE_NHSYNC|DRM_MODE_NVSYNC|DRM_MODE_PREFERRED},
	{.id=3,.clock_khz=74250,.hdisplay=1280,.hsync_start=1390,
	 .hsync_end=1430,.htotal=1650,.vdisplay=720,.vsync_start=725,
	 .vsync_end=730,.vtotal=750,.flags=DRM_MODE_PHSYNC|DRM_MODE_PVSYNC},
	{.id=4,.clock_khz=148500,.hdisplay=1920,.hsync_start=2008,
	 .hsync_end=2052,.htotal=2200,.vdisplay=1080,.vsync_start=1084,
	 .vsync_end=1089,.vtotal=1125,.flags=DRM_MODE_PHSYNC|DRM_MODE_PVSYNC},
};

const size_t drm_default_mode_count=ARRAYLEN(drm_default_modes);

static int drm_mode_check(const drm_mode*mode){
	if(unlikely(!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||
	   mode->hdisplay>mode->hsync_start||mode->hsync_start>mode->hsync_end||
	   mode->hsync_end>mode->htotal||mode->vdisplay>mode->vsync_start||
	   mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal))
		RET(EINVAL);
	return 0;
}

static int drm_bridge_mode_valid(drm_bridge*bridge,const drm_mode*mode){
	unsigned depth=0;
	int r;
	for(;bridge;bridge=bridge->next){
		if(unlikely(++depth>DRM_MAX_BRIDGES))RET(ELOOP);
		if(bridge->ops&&bridge->ops->mode_valid&&
		   (r=bridge->ops->mode_valid(bridge,mode))!=0)return r;
	}
	return 0;
}

static int drm_bridge_pre_enable(drm_bridge*bridge,const drm_mode*mode){
	drm_bridge*chain[DRM_MAX_BRIDGES];
	size_t count=0;
	int r;
	for(;bridge;bridge=bridge->next){
		if(unlikely(count>=ARRAYLEN(chain)))RET(ELOOP);
		chain[count++]=bridge;
	}
	while(count--)if(chain[count]->ops&&chain[count]->ops->atomic_pre_enable&&
	   (r=chain[count]->ops->atomic_pre_enable(chain[count],mode))!=0)return r;
	return 0;
}

static int drm_bridge_enable(drm_bridge*bridge,const drm_mode*mode){
	unsigned depth=0;
	int r;
	for(;bridge;bridge=bridge->next){
		if(unlikely(++depth>DRM_MAX_BRIDGES))RET(ELOOP);
		if(bridge->ops&&bridge->ops->atomic_enable&&
		   (r=bridge->ops->atomic_enable(bridge,mode))!=0)return r;
	}
	return 0;
}

static void drm_bridge_disable(drm_bridge*bridge){
	drm_bridge*chain[DRM_MAX_BRIDGES];
	size_t count=0;
	for(;bridge&&count<ARRAYLEN(chain);bridge=bridge->next)chain[count++]=bridge;
	for(size_t i=0;i<count;i++)if(chain[i]->ops&&chain[i]->ops->atomic_disable)
		chain[i]->ops->atomic_disable(chain[i]);
	while(count--)if(chain[count]->ops&&chain[count]->ops->atomic_post_disable)
		chain[count]->ops->atomic_post_disable(chain[count]);
}

int drm_output_commit_mode(drm_output*output,size_t index){
	const drm_mode*mode;
	drm_bridge*bridge;
	int r;
	if(unlikely(!output||!output->drm||!output->crtc||!output->encoder||
	   !output->connector||index>=output->mode_count))RET(EINVAL);
	mode=&output->timings[index],bridge=output->connector->bridge;
	CHKRET(drm_mode_check(mode));
	CHKRET(mutex_lock(&output->commit_lock));
	if(output->connector->ops&&output->connector->ops->mode_valid&&
	   (r=output->connector->ops->mode_valid(output->connector,mode))!=0)
		goto out;
	if(output->encoder->ops&&output->encoder->ops->mode_valid&&
	   (r=output->encoder->ops->mode_valid(output->encoder,mode))!=0)goto out;
	if(output->crtc->ops&&output->crtc->ops->mode_valid&&
	   (r=output->crtc->ops->mode_valid(output->crtc,mode))!=0)goto out;
	if((r=drm_bridge_mode_valid(bridge,mode))!=0)goto out;
	if(output->active){
		if(output->plane&&output->plane->ops&&output->plane->ops->disable)
			output->plane->ops->disable(output->plane,output->crtc);
		drm_bridge_disable(bridge);
		if(output->crtc->ops&&output->crtc->ops->atomic_disable)
			output->crtc->ops->atomic_disable(output->crtc);
		if(output->encoder->ops&&output->encoder->ops->atomic_disable)
			output->encoder->ops->atomic_disable(output->encoder);
		output->active=false,output->crtc->enabled=false;
		output->encoder->enabled=false;
	}
	if((r=drm_bridge_pre_enable(bridge,mode))!=0)goto out;
	if(output->encoder->ops&&output->encoder->ops->atomic_enable&&
	   (r=output->encoder->ops->atomic_enable(output->encoder,mode))!=0)
		goto fail_bridge;
	output->encoder->enabled=true;
	if(output->crtc->ops&&output->crtc->ops->atomic_enable&&
	   (r=output->crtc->ops->atomic_enable(output->crtc,mode))!=0)
		goto fail_encoder;
	output->crtc->enabled=true;
	if((r=drm_bridge_enable(bridge,mode))!=0)goto fail_crtc;
	output->current_mode=index,output->active=true;
	r=0;
	goto out;
fail_crtc:
	if(output->crtc->ops&&output->crtc->ops->atomic_disable)
		output->crtc->ops->atomic_disable(output->crtc);
	output->crtc->enabled=false;
fail_encoder:
	if(output->encoder->ops&&output->encoder->ops->atomic_disable)
		output->encoder->ops->atomic_disable(output->encoder);
	output->encoder->enabled=false;
fail_bridge:
	drm_bridge_disable(bridge);
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

static int drm_display_set_mode(device*dev,const display_mode*mode){
	drm_output*output=dev?dev->data:NULL;
	if(unlikely(!output||!mode))RET(EINVAL);
	for(size_t i=0;i<output->mode_count;i++)
		if(output->modes[i].id==mode->id)return drm_output_commit_mode(output,i);
	RET(ENOENT);
}

static int drm_display_compose(device*dev,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	drm_output*output=dev?dev->data:NULL;
	const drm_mode*mode;
	int r;
	(void)dirty;
	if(unlikely(!output||!output->plane||!output->active||
	   output->current_mode>=output->mode_count))RET(ENODEV);
	mode=&output->timings[output->current_mode];
	if(layer_count>output->plane->max_layers){
		output->hardware_composed=false;
		RET(ENOTSUP);
	}
	if(output->plane->ops->check&&
	   (r=output->plane->ops->check(
	   output->plane,output->crtc,mode,layers,layer_count))!=0){
		output->hardware_composed=false;
		return r;
	}
	r=output->plane->ops->commit(
		output->plane,output->crtc,mode,layers,layer_count
	);
	output->hardware_composed=r==0;
	return r;
}

static int drm_display_flush(device*dev,const area*dirty){
	drm_output*output=dev?dev->data:NULL;
	display_layer_view view;
	screen*scr;
	const drm_mode*mode;
	int r;
	(void)dirty;
	if(unlikely(!output||!output->active||!output->plane||
	   !(scr=display_get_screen(dev))||output->current_mode>=output->mode_count))
		RET(ENODEV);
	mode=&output->timings[output->current_mode];
	if(!output->display.layers_managed||!output->hardware_composed){
		view=(display_layer_view){
			.info={
				.id=0,.state={.opacity=255,.visible=true,.opaque=true},
				.buffer_size=scr->buffer_size,.width=scr->width,
				.height=scr->height,.stride=scr->stride,.format=scr->format,
			},
			.buffer=scr->buffer,
		};
		if((r=output->plane->ops->commit(
		   output->plane,output->crtc,mode,&view,1))!=0)return r;
	}
	dma_sync_single_for_device(dev,output->scanout_dma,
		output->scanout_size,DMA_TO_DEVICE);
	if(output->crtc->ops&&output->crtc->ops->atomic_flush)
		return output->crtc->ops->atomic_flush(output->crtc);
	return 0;
}

const display_ops drm_display_ops={
	.set_mode=drm_display_set_mode,
	.compose=drm_display_compose,
	.flush=drm_display_flush,
};

int drm_output_init(drm_output*output,device*dev,drm_device*drm,
	drm_plane*plane,drm_crtc*crtc,drm_encoder*encoder,
	drm_connector*connector,const drm_mode*modes,size_t mode_count
){
	drm_mode detected[DRM_MAX_MODES];
	size_t count=0,preferred=0,max_size=0,required;
	uint64_t refresh;
	uintn_t flags;
	int r;
	if(unlikely(!output||!dev||dev->data!=output||!drm||!drm->registered||
	   !plane||!crtc||!encoder||!connector))RET(EINVAL);
	if(connector->ops&&connector->ops->get_modes){
		r=connector->ops->get_modes(connector,detected,ARRAYLEN(detected));
		if(r>0){modes=detected,mode_count=(size_t)r;}
		else if(r!=0&&r!=ENODEV)return r;
	}
	if(!modes||!mode_count)modes=drm_default_modes,
		mode_count=drm_default_mode_count;
	if(unlikely(mode_count>DRM_MAX_MODES))RET(E2BIG);
	output->drm=drm,output->dev=dev,output->plane=plane,output->crtc=crtc;
	output->encoder=encoder,output->connector=connector;
	output->scanout_dma=UINT64_MAX;
	mutex_init(&output->commit_lock,"drm-output-commit");
	for(size_t i=0;i<mode_count;i++){
		CHKRET(drm_mode_check(&modes[i]));
		output->timings[count]=modes[i];
		refresh=(uint64_t)modes[i].clock_khz*1000000ULL/
			((uint64_t)modes[i].htotal*modes[i].vtotal);
		if(modes[i].flags&DRM_MODE_INTERLACE)refresh*=2;
		output->modes[count]=(display_mode){
			.id=modes[i].id,.refresh_millihz=(uint32_t)MIN(refresh,UINT32_MAX),
			.width=modes[i].hdisplay,.height=modes[i].vdisplay,
			.stride=(size_t)modes[i].hdisplay*4,
			.format=FORMAT_BGRA8888,
			.flags=(modes[i].flags&DRM_MODE_PREFERRED)?
				DISPLAY_MODE_PREFERRED:0,
		};
		CHKRET(display_mode_required_size(&output->modes[count],&required));
		output->modes[count].buffer_length=required;
		if(required>max_size)max_size=required;
		if(modes[i].flags&DRM_MODE_PREFERRED)preferred=count;
		count++;
	}
	output->mode_count=count,output->scanout_size=max_size;
	output->scanout=dma_alloc_coherent(dev,max_size,&output->scanout_dma);
	if(unlikely(!output->scanout))RET(ENOMEM);
	connector->encoder=encoder,encoder->possible_crtcs|=BIT(crtc->index);
	if(connector->ops&&connector->ops->detect)
		connector->status=connector->ops->detect(connector);
	if(connector->bridge&&(r=drm_bridge_attach(encoder,connector->bridge))!=0)
		goto fail_dma;
	if((r=drm_output_commit_mode(output,preferred))!=0)goto fail_dma;
	if((r=display_device_init(&output->display,dev,output->scanout,max_size,
	   output->modes,count,preferred))!=0)goto fail_disable;
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->output_count>=DRM_MAX_OUTPUTS)r=ENOSPC;
	else drm->outputs[drm->output_count++]=output,r=0;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	if(r)goto fail_disable;
	output->current_mode=preferred;
	return 0;
fail_disable:
	if(output->active){
		drm_bridge_disable(connector->bridge);
		if(crtc->ops&&crtc->ops->atomic_disable)crtc->ops->atomic_disable(crtc);
		if(encoder->ops&&encoder->ops->atomic_disable)
			encoder->ops->atomic_disable(encoder);
		output->active=false;
	}
fail_dma:
	dma_free_coherent(dev,max_size,output->scanout,output->scanout_dma);
	output->scanout=NULL,output->scanout_dma=UINT64_MAX;
	return r;
}
