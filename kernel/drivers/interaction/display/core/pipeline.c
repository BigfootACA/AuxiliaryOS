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
#include<kernel/interaction/display/display.h>

int display_pipeline_init(display_pipeline*pipeline,device*dev,const char*name){
	if(unlikely(!pipeline||!dev||!name||!*name))RET(EINVAL);
	memzero(pipeline,sizeof(*pipeline));
	pipeline->dev=dev,pipeline->name=name,pipeline->initialized=true;
	spinlock_init(&pipeline->lock);
	return 0;
}

int display_pipeline_deinit(display_pipeline*pipeline){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->plane_count||pipeline->crtc_count||pipeline->encoder_count||pipeline->connector_count||pipeline->bridge_count||pipeline->output_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	pipeline->initialized=false,pipeline->dev=NULL,pipeline->name=NULL;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_plane_register(display_pipeline*pipeline,display_plane*plane){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!plane||!plane->dev||!plane->ops||!plane->ops->commit))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(plane->pipeline&&plane->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(pipeline->plane_count>=DISPLAY_PIPELINE_MAX_PLANES){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->plane_count;i++)if(pipeline->planes[i]==plane){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	plane->pipeline=pipeline;
	pipeline->planes[pipeline->plane_count++]=plane;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_plane_unregister(display_plane*plane){
	display_pipeline*pipeline=plane?plane->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->output_count;i++)if(pipeline->outputs[i]&&pipeline->outputs[i]->plane==plane){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(index=0;index<pipeline->plane_count&&pipeline->planes[index]!=plane;index++);
	if(index==pipeline->plane_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=index+1U;i<pipeline->plane_count;i++)
		pipeline->planes[i-1U]=pipeline->planes[i];
	pipeline->planes[--pipeline->plane_count]=NULL;
	plane->pipeline=NULL,plane->possible_crtcs=0;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_crtc_register(display_pipeline*pipeline,display_crtc*crtc){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!crtc||!crtc->dev||!crtc->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(crtc->pipeline&&crtc->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(crtc->primary&&crtc->primary->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(pipeline->crtc_count>=DISPLAY_PIPELINE_MAX_CRTCS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->crtc_count;i++)if(pipeline->crtcs[i]==crtc){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	crtc->pipeline=pipeline,crtc->index=(unsigned)pipeline->crtc_count;
	pipeline->crtcs[pipeline->crtc_count++]=crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

static uint32_t display_remove_mask_bit(uint32_t value,unsigned bit){
	uint32_t lower=bit?value&((uint32_t)BIT(bit)-1U):0;
	return lower|((value>>(bit+1U))<<bit);
}

int display_crtc_unregister(display_crtc*crtc){
	display_pipeline*pipeline=crtc?crtc->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(crtc->enabled){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->output_count;i++)if(pipeline->outputs[i]&&pipeline->outputs[i]->crtc==crtc){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(index=0;index<pipeline->crtc_count&&pipeline->crtcs[index]!=crtc;index++);
	if(index==pipeline->crtc_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=0;i<pipeline->plane_count;i++)
		pipeline->planes[i]->possible_crtcs=display_remove_mask_bit(pipeline->planes[i]->possible_crtcs,(unsigned)index);
	for(size_t i=0;i<pipeline->encoder_count;i++)
		pipeline->encoders[i]->possible_crtcs=display_remove_mask_bit(pipeline->encoders[i]->possible_crtcs,(unsigned)index);
	for(size_t i=index+1U;i<pipeline->crtc_count;i++){
		pipeline->crtcs[i-1U]=pipeline->crtcs[i];
		pipeline->crtcs[i-1U]->index=(unsigned)(i-1U);
	}
	pipeline->crtcs[--pipeline->crtc_count]=NULL;
	crtc->pipeline=NULL,crtc->primary=NULL,crtc->possible_encoders=0;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_encoder_register(display_pipeline*pipeline,display_encoder*encoder){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!encoder||!encoder->dev||!encoder->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(encoder->pipeline&&encoder->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(pipeline->encoder_count>=DISPLAY_PIPELINE_MAX_ENCODERS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->encoder_count;i++)if(pipeline->encoders[i]==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	encoder->pipeline=pipeline,encoder->index=(unsigned)pipeline->encoder_count;
	pipeline->encoders[pipeline->encoder_count++]=encoder;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_encoder_unregister(display_encoder*encoder){
	display_pipeline*pipeline=encoder?encoder->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(encoder->enabled){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->output_count;i++)if(pipeline->outputs[i]&&pipeline->outputs[i]->encoder==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->connector_count;i++)if(pipeline->connectors[i]->encoder==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->bridge_count;i++)if(pipeline->bridges[i]->encoder==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(index=0;index<pipeline->encoder_count&&pipeline->encoders[index]!=encoder;index++);
	if(index==pipeline->encoder_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=0;i<pipeline->crtc_count;i++)
		pipeline->crtcs[i]->possible_encoders=display_remove_mask_bit(pipeline->crtcs[i]->possible_encoders,(unsigned)index);
	for(size_t i=index+1U;i<pipeline->encoder_count;i++){
		pipeline->encoders[i-1U]=pipeline->encoders[i];
		pipeline->encoders[i-1U]->index=(unsigned)(i-1U);
	}
	pipeline->encoders[--pipeline->encoder_count]=NULL;
	encoder->pipeline=NULL,encoder->possible_crtcs=0;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_connector_register(display_pipeline*pipeline,display_connector*connector){
	unsigned depth=0;
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!connector||!connector->dev||!connector->ops))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(connector->pipeline&&connector->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(connector->encoder&&connector->encoder->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	for(display_bridge*bridge=connector->bridge;bridge;bridge=bridge->next){
		if(++depth>DISPLAY_PIPELINE_MAX_BRIDGES){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(ELOOP);
		}
		if(bridge->pipeline&&bridge->pipeline!=pipeline){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(EBUSY);
		}
	}
	if(pipeline->connector_count>=DISPLAY_PIPELINE_MAX_CONNECTORS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->connector_count;i++)
		if(pipeline->connectors[i]==connector){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(EEXIST);
		}
	connector->pipeline=pipeline,connector->index=(unsigned)pipeline->connector_count;
	pipeline->connectors[pipeline->connector_count++]=connector;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_connector_unregister(display_connector*connector){
	display_pipeline*pipeline=connector?connector->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->output_count;i++)if(pipeline->outputs[i]&&pipeline->outputs[i]->connector==connector){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(index=0;index<pipeline->connector_count&&pipeline->connectors[index]!=connector;index++);
	if(index==pipeline->connector_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=index+1U;i<pipeline->connector_count;i++){
		pipeline->connectors[i-1U]=pipeline->connectors[i];
		pipeline->connectors[i-1U]->index=(unsigned)(i-1U);
	}
	pipeline->connectors[--pipeline->connector_count]=NULL;
	connector->pipeline=NULL,connector->encoder=NULL,connector->bridge=NULL;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_bridge_register(display_pipeline*pipeline,display_bridge*bridge){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!bridge||!bridge->dev||!bridge->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(bridge->pipeline&&bridge->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(bridge->next){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(pipeline->bridge_count>=DISPLAY_PIPELINE_MAX_BRIDGES){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->bridge_count;i++)if(pipeline->bridges[i]==bridge){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	bridge->pipeline=pipeline;
	pipeline->bridges[pipeline->bridge_count++]=bridge;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_bridge_unregister(display_bridge*bridge){
	display_pipeline*pipeline=bridge?bridge->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(bridge->encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->connector_count;i++)
		for(display_bridge*it=pipeline->connectors[i]->bridge;it;it=it->next)
			if(it==bridge){
				spinlock_unlock_irqrestore(&pipeline->lock,flags);
				RET(EBUSY);
			}
	for(index=0;index<pipeline->bridge_count&&pipeline->bridges[index]!=bridge;index++);
	if(index==pipeline->bridge_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=index+1U;i<pipeline->bridge_count;i++)
		pipeline->bridges[i-1U]=pipeline->bridges[i];
	pipeline->bridges[--pipeline->bridge_count]=NULL;
	bridge->pipeline=NULL,bridge->next=NULL;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

display_crtc*display_crtc_find_encoder(display_pipeline*pipeline,unsigned encoder_index){
	display_crtc*result=NULL;
	uintn_t flags;
	if(unlikely(!pipeline||encoder_index>=DISPLAY_PIPELINE_MAX_ENCODERS))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->crtc_count;i++)if(pipeline->crtcs[i]->possible_encoders&BIT(encoder_index)){
		result=pipeline->crtcs[i];
		break;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return result;
}

display_plane*display_plane_find_crtc(display_pipeline*pipeline,unsigned crtc_index){
	display_plane*result=NULL;
	uintn_t flags;
	if(unlikely(!pipeline||crtc_index>=DISPLAY_PIPELINE_MAX_CRTCS))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->plane_count;i++)if(pipeline->planes[i]->possible_crtcs&BIT(crtc_index)){
		result=pipeline->planes[i];
		break;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return result;
}

void display_crtc_handle_vblank(display_crtc*crtc){
	if(unlikely(!crtc||!crtc->pipeline||!crtc->pipeline->initialized))return;
	__atomic_add_fetch(&crtc->vblank_count,1,__ATOMIC_RELAXED);
}

uint64_t display_crtc_vblank_count(const display_crtc*crtc){
	if(unlikely(!crtc))return 0;
	return __atomic_load_n(&crtc->vblank_count,__ATOMIC_RELAXED);
}

int display_bridge_attach(display_encoder*encoder,display_bridge*bridge){
	display_bridge*chain[DISPLAY_PIPELINE_MAX_BRIDGES];
	bool claimed[DISPLAY_PIPELINE_MAX_BRIDGES];
	display_bridge*it;
	display_pipeline*pipeline;
	size_t count=0;
	unsigned depth=0;
	uintn_t flags;
	int r;
	if(unlikely(!encoder||!bridge||!(pipeline=encoder->pipeline)||
		encoder->pipeline!=bridge->pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(it=bridge;it;it=it->next){
		bool registered=false;
		if(unlikely(++depth>DISPLAY_PIPELINE_MAX_BRIDGES)){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(ELOOP);
		}
		for(size_t i=0;i<pipeline->bridge_count;i++)
			if(pipeline->bridges[i]==it){
				registered=true;
				break;
			}
		if(unlikely(!registered||(it->encoder&&it->encoder!=encoder))){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(registered?EBUSY:ENODEV);
		}
		chain[count]=it;
		claimed[count++]=it->encoder==NULL;
		it->encoder=encoder;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	for(size_t attached=0;attached<count;attached++)if(
		chain[attached]->ops&&chain[attached]->ops->attach&&
		(r=chain[attached]->ops->attach(chain[attached],encoder))!=0
	){
		flags=spinlock_lock_irqsave(&pipeline->lock);
		for(size_t i=0;i<count;i++)if(claimed[i]&&chain[i]->encoder==encoder)
			chain[i]->encoder=NULL;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return r;
	}
	return 0;
}
