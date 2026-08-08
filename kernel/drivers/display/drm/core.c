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

static spinlock drm_registry_lock=spinlock_initiator;
static drm_device*drm_devices;

int drm_device_register(drm_device*drm,device*dev,const char*name){
	drm_device*it;
	if(unlikely(!drm||!dev||!name||!*name))RET(EINVAL);
	spinlock_lock(&drm_registry_lock);
	for(it=drm_devices;it;it=it->next)
		if(it==drm||strcmp(it->name,name)==0)break;
	if(it){spinlock_unlock(&drm_registry_lock);RET(EEXIST);}
	memzero(drm,sizeof(*drm));
	drm->dev=dev,drm->name=name,drm->registered=true;
	spinlock_init(&drm->lock);
	drm->next=drm_devices,drm_devices=drm;
	spinlock_unlock(&drm_registry_lock);
	return 0;
}

int drm_device_unregister(drm_device*drm){
	drm_device**at;
	if(unlikely(!drm))RET(EINVAL);
	spinlock_lock(&drm_registry_lock);
	if(drm->plane_count||drm->crtc_count||drm->encoder_count||
	   drm->connector_count||drm->bridge_count||drm->output_count){
		spinlock_unlock(&drm_registry_lock);RET(EBUSY);
	}
	for(at=&drm_devices;*at&&*at!=drm;at=&(*at)->next);
	if(!*at){spinlock_unlock(&drm_registry_lock);RET(ENOENT);}
	*at=drm->next,drm->next=NULL,drm->registered=false;
	spinlock_unlock(&drm_registry_lock);
	return 0;
}

drm_device*drm_device_find(const char*name){
	drm_device*it;
	if(unlikely(!name))return NULL;
	spinlock_lock(&drm_registry_lock);
	for(it=drm_devices;it;it=it->next)
		if(it->registered&&strcmp(it->name,name)==0)break;
	spinlock_unlock(&drm_registry_lock);
	return it;
}

int drm_plane_register(drm_device*drm,drm_plane*plane){
	uintn_t flags;
	if(unlikely(!drm||!drm->registered||!plane||!plane->dev||
	   !plane->ops||!plane->ops->commit))RET(EINVAL);
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->plane_count>=DRM_MAX_PLANES){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<drm->plane_count;i++)if(drm->planes[i]==plane){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(EEXIST);
	}
	plane->drm=drm;
	drm->planes[drm->plane_count++]=plane;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return 0;
}

int drm_crtc_register(drm_device*drm,drm_crtc*crtc){
	uintn_t flags;
	if(unlikely(!drm||!drm->registered||!crtc||!crtc->dev||!crtc->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->crtc_count>=DRM_MAX_CRTCS){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<drm->crtc_count;i++)if(drm->crtcs[i]==crtc){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(EEXIST);
	}
	crtc->drm=drm,crtc->index=(unsigned)drm->crtc_count;
	drm->crtcs[drm->crtc_count++]=crtc;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return 0;
}

int drm_encoder_register(drm_device*drm,drm_encoder*encoder){
	uintn_t flags;
	if(unlikely(!drm||!drm->registered||!encoder||!encoder->dev||!encoder->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->encoder_count>=DRM_MAX_ENCODERS){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<drm->encoder_count;i++)if(drm->encoders[i]==encoder){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(EEXIST);
	}
	encoder->drm=drm,encoder->index=(unsigned)drm->encoder_count;
	drm->encoders[drm->encoder_count++]=encoder;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return 0;
}

int drm_connector_register(drm_device*drm,drm_connector*connector){
	uintn_t flags;
	if(unlikely(!drm||!drm->registered||!connector||!connector->dev||
	   !connector->ops))RET(EINVAL);
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->connector_count>=DRM_MAX_CONNECTORS){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<drm->connector_count;i++)
		if(drm->connectors[i]==connector){
			spinlock_unlock_irqrestore(&drm->lock,flags);RET(EEXIST);
		}
	connector->drm=drm,connector->index=(unsigned)drm->connector_count;
	drm->connectors[drm->connector_count++]=connector;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return 0;
}

int drm_bridge_register(drm_device*drm,drm_bridge*bridge){
	uintn_t flags;
	if(unlikely(!drm||!drm->registered||!bridge||!bridge->dev||!bridge->ops))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&drm->lock);
	if(drm->bridge_count>=DRM_MAX_BRIDGES){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(ENOSPC);
	}
	for(size_t i=0;i<drm->bridge_count;i++)if(drm->bridges[i]==bridge){
		spinlock_unlock_irqrestore(&drm->lock,flags);RET(EEXIST);
	}
	bridge->drm=drm;
	drm->bridges[drm->bridge_count++]=bridge;
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return 0;
}

drm_crtc*drm_crtc_find_encoder(drm_device*drm,unsigned encoder_index){
	drm_crtc*result=NULL;
	uintn_t flags;
	if(unlikely(!drm||encoder_index>=DRM_MAX_ENCODERS))return NULL;
	flags=spinlock_lock_irqsave(&drm->lock);
	for(size_t i=0;i<drm->crtc_count;i++)if(
	   drm->crtcs[i]->possible_encoders&BIT(encoder_index)){
		result=drm->crtcs[i];break;
	}
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return result;
}

drm_plane*drm_plane_find_crtc(drm_device*drm,unsigned crtc_index){
	drm_plane*result=NULL;
	uintn_t flags;
	if(unlikely(!drm||crtc_index>=DRM_MAX_CRTCS))return NULL;
	flags=spinlock_lock_irqsave(&drm->lock);
	for(size_t i=0;i<drm->plane_count;i++)if(
	   drm->planes[i]->possible_crtcs&BIT(crtc_index)){
		result=drm->planes[i];break;
	}
	spinlock_unlock_irqrestore(&drm->lock,flags);
	return result;
}

void drm_crtc_handle_vblank(drm_crtc*crtc){
	if(unlikely(!crtc||!crtc->drm||!crtc->drm->registered))return;
	__atomic_add_fetch(&crtc->vblank_count,1,__ATOMIC_RELAXED);
}

uint64_t drm_crtc_vblank_count(const drm_crtc*crtc){
	if(unlikely(!crtc))return 0;
	return __atomic_load_n(&crtc->vblank_count,__ATOMIC_RELAXED);
}

int drm_bridge_attach(drm_encoder*encoder,drm_bridge*bridge){
	drm_bridge*it;
	unsigned depth=0;
	int r;
	if(unlikely(!encoder||!bridge||encoder->drm!=bridge->drm))RET(EINVAL);
	for(it=bridge;it;it=it->next){
		if(unlikely(++depth>DRM_MAX_BRIDGES))RET(ELOOP);
		if(it->encoder&&it->encoder!=encoder)RET(EBUSY);
		it->encoder=encoder;
		if(it->ops&&it->ops->attach&&(r=it->ops->attach(it,encoder))!=0)
			return r;
	}
	return 0;
}
