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
#include<kernel/driver/display.h>
#include<kernel/log.h>

const display_timing display_default_timings[]={
	{.id=0,.clock_khz=25175,.hdisplay=640,.hsync_start=656,
	 .hsync_end=752,.htotal=800,.vdisplay=480,.vsync_start=490,
	 .vsync_end=492,.vtotal=525,.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC},
	{.id=1,.clock_khz=40000,.hdisplay=800,.hsync_start=840,
	 .hsync_end=968,.htotal=1056,.vdisplay=600,.vsync_start=601,
	 .vsync_end=605,.vtotal=628,.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC},
	{.id=2,.clock_khz=65000,.hdisplay=1024,.hsync_start=1048,
	 .hsync_end=1184,.htotal=1344,.vdisplay=768,.vsync_start=771,
	 .vsync_end=777,.vtotal=806,
	 .flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|DISPLAY_TIMING_PREFERRED},
	{.id=3,.clock_khz=74250,.hdisplay=1280,.hsync_start=1390,
	 .hsync_end=1430,.htotal=1650,.vdisplay=720,.vsync_start=725,
	 .vsync_end=730,.vtotal=750,.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC},
	{.id=4,.clock_khz=148500,.hdisplay=1920,.hsync_start=2008,
	 .hsync_end=2052,.htotal=2200,.vdisplay=1080,.vsync_start=1084,
	 .vsync_end=1089,.vtotal=1125,.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC},
};

const size_t display_default_timing_count=ARRAYLEN(display_default_timings);

static int display_timing_check(const display_timing*mode){
	if(unlikely(!mode||!mode->clock_khz||!mode->hdisplay||!mode->vdisplay||
	   mode->hdisplay>mode->hsync_start||mode->hsync_start>mode->hsync_end||
	   mode->hsync_end>mode->htotal||mode->vdisplay>mode->vsync_start||
	   mode->vsync_start>mode->vsync_end||mode->vsync_end>mode->vtotal))
		RET(EINVAL);
	return 0;
}

static int display_bridge_mode_valid(display_bridge*bridge,const display_timing*mode){
	unsigned depth=0;
	int r;
	for(;bridge;bridge=bridge->next){
		if(unlikely(++depth>DISPLAY_PIPELINE_MAX_BRIDGES))RET(ELOOP);
		if(bridge->ops&&bridge->ops->mode_valid&&
		   (r=bridge->ops->mode_valid(bridge,mode))!=0)return r;
	}
	return 0;
}

static int display_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	display_bridge*chain[DISPLAY_PIPELINE_MAX_BRIDGES];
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

static int display_bridge_enable(display_bridge*bridge,const display_timing*mode){
	unsigned depth=0;
	int r;
	for(;bridge;bridge=bridge->next){
		if(unlikely(++depth>DISPLAY_PIPELINE_MAX_BRIDGES))RET(ELOOP);
		if(bridge->ops&&bridge->ops->atomic_enable&&
		   (r=bridge->ops->atomic_enable(bridge,mode))!=0)return r;
	}
	return 0;
}

static void display_bridge_disable(display_bridge*bridge){
	display_bridge*chain[DISPLAY_PIPELINE_MAX_BRIDGES];
	size_t count=0;
	for(;bridge&&count<ARRAYLEN(chain);bridge=bridge->next)chain[count++]=bridge;
	for(size_t i=0;i<count;i++)if(chain[i]->ops&&chain[i]->ops->atomic_disable)
		chain[i]->ops->atomic_disable(chain[i]);
	while(count--)if(chain[count]->ops&&chain[count]->ops->atomic_post_disable)
		chain[count]->ops->atomic_post_disable(chain[count]);
}

int display_output_set_timing(display_output*output,size_t index){
	const display_timing*mode;
	display_bridge*bridge;
	int r;
	if(unlikely(!output||!output->pipeline||!output->crtc||!output->encoder||
	   !output->connector||index>=output->mode_count))RET(EINVAL);
	mode=&output->timings[index],bridge=output->connector->bridge;
	CHKRET(display_timing_check(mode));
	CHKRET(mutex_lock(&output->commit_lock));
	if(output->connector->ops&&output->connector->ops->mode_valid&&
	   (r=output->connector->ops->mode_valid(output->connector,mode))!=0)
		goto out;
	if(output->encoder->ops&&output->encoder->ops->mode_valid&&
	   (r=output->encoder->ops->mode_valid(output->encoder,mode))!=0)goto out;
	if(output->crtc->ops&&output->crtc->ops->mode_valid&&
	   (r=output->crtc->ops->mode_valid(output->crtc,mode))!=0)goto out;
	if((r=display_bridge_mode_valid(bridge,mode))!=0)goto out;
	if(output->active){
		if(output->plane&&output->plane->ops&&output->plane->ops->disable)
			output->plane->ops->disable(output->plane,output->crtc);
		display_bridge_disable(bridge);
		if(output->crtc->ops&&output->crtc->ops->atomic_disable)
			output->crtc->ops->atomic_disable(output->crtc);
		if(output->encoder->ops&&output->encoder->ops->atomic_disable)
			output->encoder->ops->atomic_disable(output->encoder);
		output->active=false,output->crtc->enabled=false;
		output->encoder->enabled=false;
	}
	if((r=display_bridge_pre_enable(bridge,mode))!=0)goto out;
	if(output->encoder->ops&&output->encoder->ops->atomic_enable&&
	   (r=output->encoder->ops->atomic_enable(output->encoder,mode))!=0)
		goto fail_bridge;
	output->encoder->enabled=true;
	if(output->crtc->ops&&output->crtc->ops->atomic_enable&&
	   (r=output->crtc->ops->atomic_enable(output->crtc,mode))!=0)
		goto fail_encoder;
	output->crtc->enabled=true;
	if((r=display_bridge_enable(bridge,mode))!=0)goto fail_crtc;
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
	display_bridge_disable(bridge);
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_pipeline_set_mode(device*dev,const display_mode*mode){
	display_output*output=dev?dev->data:NULL;
	if(unlikely(!output||!mode))RET(EINVAL);
	for(size_t i=0;i<output->mode_count;i++)
		if(output->modes[i].id==mode->id)return display_output_set_timing(output,i);
	RET(ENOENT);
}

static int display_pipeline_compose(device*dev,const display_layer_view*layers,
	size_t layer_count,const area*dirty
){
	display_output*output=dev?dev->data:NULL;
	const display_timing*mode;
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

static int display_pipeline_flush(device*dev,const area*dirty){
	display_output*output=dev?dev->data:NULL;
	display_layer_view view;
	screen*scr;
	const display_timing*mode;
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

const display_ops display_pipeline_ops={
	.set_mode=display_pipeline_set_mode,
	.compose=display_pipeline_compose,
	.flush=display_pipeline_flush,
};

int display_output_init(display_output*output,device*dev,display_pipeline*pipeline,
	display_plane*plane,display_crtc*crtc,display_encoder*encoder,
	display_connector*connector,const display_timing*modes,size_t mode_count
){
	display_timing detected[DISPLAY_MAX_TIMINGS];
	size_t count=0,preferred=0,max_size=0,required;
	uint64_t refresh;
	uintn_t flags;
	int r;
	if(unlikely(!output||!dev||dev->data!=output||!pipeline||!pipeline->initialized||
	   !plane||!crtc||!encoder||!connector))RET(EINVAL);
	if(connector->ops&&connector->ops->get_modes){
		r=connector->ops->get_modes(connector,detected,ARRAYLEN(detected));
		if(r>0){modes=detected,mode_count=(size_t)r;}
		else if(r!=0&&r!=ENODEV)return r;
	}
	if(!modes||!mode_count)modes=display_default_timings,
		mode_count=display_default_timing_count;
	if(unlikely(mode_count>DISPLAY_MAX_TIMINGS))RET(E2BIG);
	output->pipeline=pipeline,output->dev=dev,output->plane=plane,output->crtc=crtc;
	output->encoder=encoder,output->connector=connector;
	output->scanout_dma=UINT64_MAX;
	mutex_init(&output->commit_lock,"pipeline-output-commit");
	for(size_t i=0;i<mode_count;i++){
		CHKRET(display_timing_check(&modes[i]));
		output->timings[count]=modes[i];
		refresh=(uint64_t)modes[i].clock_khz*1000000ULL/
			((uint64_t)modes[i].htotal*modes[i].vtotal);
		if(modes[i].flags&DISPLAY_TIMING_INTERLACE)refresh*=2;
		output->modes[count]=(display_mode){
			.id=modes[i].id,.refresh_millihz=(uint32_t)MIN(refresh,UINT32_MAX),
			.width=modes[i].hdisplay,.height=modes[i].vdisplay,
			.stride=(size_t)modes[i].hdisplay*4,
			.format=FORMAT_BGRA8888,
			.flags=(modes[i].flags&DISPLAY_TIMING_PREFERRED)?
				DISPLAY_MODE_PREFERRED:0,
		};
		CHKRET(display_mode_required_size(&output->modes[count],&required));
		output->modes[count].buffer_length=required;
		if(required>max_size)max_size=required;
		if(modes[i].flags&DISPLAY_TIMING_PREFERRED)preferred=count;
		count++;
	}
	output->mode_count=count,output->scanout_size=max_size;
	output->scanout=dma_alloc_coherent(dev,max_size,&output->scanout_dma);
	if(unlikely(!output->scanout))RET(ENOMEM);
	connector->encoder=encoder,encoder->possible_crtcs|=BIT(crtc->index);
	if(connector->ops&&connector->ops->detect)
		connector->status=connector->ops->detect(connector);
	if(connector->bridge&&(r=display_bridge_attach(encoder,connector->bridge))!=0)
		goto fail_dma;
	if((r=display_output_set_timing(output,preferred))!=0)goto fail_dma;
	if((r=display_device_init(&output->display,dev,output->scanout,max_size,
	   output->modes,count,preferred))!=0)goto fail_disable;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->output_count>=DISPLAY_PIPELINE_MAX_OUTPUTS)r=ENOSPC;
	else pipeline->outputs[pipeline->output_count++]=output,r=0;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	if(r)goto fail_disable;
	output->current_mode=preferred;
	return 0;
fail_disable:
	if(output->active){
		display_bridge_disable(connector->bridge);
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
