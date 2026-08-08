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
#include<kernel/driver/display.h>

int display_pipeline_init(display_pipeline*pipeline,device*dev,const char*name){
	if(unlikely(!pipeline||!dev||!name||!*name))RET(EINVAL);
	memzero(pipeline,sizeof(*pipeline));
	pipeline->dev=dev,pipeline->name=name,pipeline->initialized=true;
	spinlock_init(&pipeline->lock);
	return 0;
}

int display_plane_register(display_pipeline*pipeline,display_plane*plane){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!plane||!plane->dev||
	   !plane->ops||!plane->ops->commit))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->plane_count>=DISPLAY_PIPELINE_MAX_PLANES){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->plane_count;i++)if(pipeline->planes[i]==plane){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(EEXIST);
	}
	plane->pipeline=pipeline;
	pipeline->planes[pipeline->plane_count++]=plane;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_crtc_register(display_pipeline*pipeline,display_crtc*crtc){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!crtc||!crtc->dev||!crtc->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->crtc_count>=DISPLAY_PIPELINE_MAX_CRTCS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->crtc_count;i++)if(pipeline->crtcs[i]==crtc){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(EEXIST);
	}
	crtc->pipeline=pipeline,crtc->index=(unsigned)pipeline->crtc_count;
	pipeline->crtcs[pipeline->crtc_count++]=crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_encoder_register(display_pipeline*pipeline,display_encoder*encoder){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!encoder||!encoder->dev||!encoder->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->encoder_count>=DISPLAY_PIPELINE_MAX_ENCODERS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->encoder_count;i++)if(pipeline->encoders[i]==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(EEXIST);
	}
	encoder->pipeline=pipeline,encoder->index=(unsigned)pipeline->encoder_count;
	pipeline->encoders[pipeline->encoder_count++]=encoder;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_connector_register(display_pipeline*pipeline,display_connector*connector){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!connector||!connector->dev||
	   !connector->ops))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->connector_count>=DISPLAY_PIPELINE_MAX_CONNECTORS){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->connector_count;i++)
		if(pipeline->connectors[i]==connector){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(EEXIST);
		}
	connector->pipeline=pipeline,connector->index=(unsigned)pipeline->connector_count;
	pipeline->connectors[pipeline->connector_count++]=connector;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_bridge_register(display_pipeline*pipeline,display_bridge*bridge){
	uintn_t flags;
	if(unlikely(!pipeline||!pipeline->initialized||!bridge||!bridge->dev||!bridge->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->bridge_count>=DISPLAY_PIPELINE_MAX_BRIDGES){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<pipeline->bridge_count;i++)if(pipeline->bridges[i]==bridge){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);RET(EEXIST);
	}
	bridge->pipeline=pipeline;
	pipeline->bridges[pipeline->bridge_count++]=bridge;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

display_crtc*display_crtc_find_encoder(display_pipeline*pipeline,unsigned encoder_index){
	display_crtc*result=NULL;
	uintn_t flags;
	if(unlikely(!pipeline||encoder_index>=DISPLAY_PIPELINE_MAX_ENCODERS))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->crtc_count;i++)if(
	   pipeline->crtcs[i]->possible_encoders&BIT(encoder_index)){
		result=pipeline->crtcs[i];break;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return result;
}

display_plane*display_plane_find_crtc(display_pipeline*pipeline,unsigned crtc_index){
	display_plane*result=NULL;
	uintn_t flags;
	if(unlikely(!pipeline||crtc_index>=DISPLAY_PIPELINE_MAX_CRTCS))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->plane_count;i++)if(
	   pipeline->planes[i]->possible_crtcs&BIT(crtc_index)){
		result=pipeline->planes[i];break;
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
	display_bridge*it;
	unsigned depth=0;
	int r;
	if(unlikely(!encoder||!bridge||encoder->pipeline!=bridge->pipeline))RET(EINVAL);
	for(it=bridge;it;it=it->next){
		if(unlikely(++depth>DISPLAY_PIPELINE_MAX_BRIDGES))RET(ELOOP);
		if(it->encoder&&it->encoder!=encoder)RET(EBUSY);
		it->encoder=encoder;
		if(it->ops&&it->ops->attach&&(r=it->ops->attach(it,encoder))!=0)
			return r;
	}
	return 0;
}
