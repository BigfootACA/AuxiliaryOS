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
#include<stdlib.h>
#include<string.h>
#include"pipeline-private.h"

#define DISPLAY_PIPELINE_INITIAL_ROUTE_CAPACITY 8U

static bool display_pipeline_objects_registered_locked(
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	display_encoder*encoder
){
	bool plane_registered=false;
	if(unlikely(
		!pipeline||!pipeline->initialized||!plane||!crtc||!encoder||
		plane->pipeline!=pipeline||crtc->pipeline!=pipeline||
		encoder->pipeline!=pipeline
	))return false;
	if(
		crtc->index>=pipeline->crtc_count||encoder->index>=pipeline->encoder_count||
		pipeline->crtcs[crtc->index]!=crtc||pipeline->encoders[encoder->index]!=encoder
	)return false;
	for(size_t i=0;i<pipeline->plane_count;i++)if(pipeline->planes[i]==plane){
		plane_registered=true;
		break;
	}
	return plane_registered;
}

static bool display_pipeline_route_equal(
	const display_pipeline_route*route,display_plane*plane,display_crtc*crtc,
	display_encoder*encoder
){
	return route->plane==plane&&route->crtc==crtc&&route->encoder==encoder;
}

bool display_pipeline_plane_route_valid_locked(
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc
){
	if(crtc->index<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS&&
		(plane->possible_crtcs&(uint32_t)BIT(crtc->index)))return true;
	for(size_t i=0;i<pipeline->route_count;i++)
		if(pipeline->routes[i].plane==plane&&pipeline->routes[i].crtc==crtc)
			return true;
	return false;
}

bool display_pipeline_encoder_route_valid_locked(
	display_pipeline*pipeline,display_crtc*crtc,display_encoder*encoder
){
	bool legacy=crtc->index<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS&&
		encoder->index<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS&&
		(encoder->possible_crtcs&(uint32_t)BIT(crtc->index))&&
		(crtc->possible_encoders&(uint32_t)BIT(encoder->index));
	if(legacy)return true;
	for(size_t i=0;i<pipeline->route_count;i++)
		if(pipeline->routes[i].crtc==crtc&&pipeline->routes[i].encoder==encoder)
			return true;
	return false;
}

bool display_pipeline_route_valid_locked(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
){
	display_pipeline*pipeline=plane?plane->pipeline:NULL;
	if(!display_pipeline_objects_registered_locked(pipeline,plane,crtc,encoder))return false;
	for(size_t i=0;i<pipeline->route_count;i++)
		if(display_pipeline_route_equal(&pipeline->routes[i],plane,crtc,encoder))
			return true;
	return display_pipeline_plane_route_valid_locked(pipeline,plane,crtc)&&
		display_pipeline_encoder_route_valid_locked(pipeline,crtc,encoder);
}

bool display_pipeline_route_valid(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
){
	display_pipeline*pipeline=plane?plane->pipeline:NULL;
	uintn_t flags;
	bool valid;
	if(unlikely(!pipeline))return false;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	valid=display_pipeline_route_valid_locked(plane,crtc,encoder);
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return valid;
}

static int display_pipeline_routes_reserve(display_pipeline*pipeline,size_t required){
	display_pipeline_route*routes=NULL,*old_routes;
	size_t capacity;
	uintn_t flags;
	int r=0;
	if(unlikely(!pipeline||!required))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(pipeline->route_capacity>=required){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return 0;
	}
	capacity=pipeline->route_capacity?:DISPLAY_PIPELINE_INITIAL_ROUTE_CAPACITY;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){
			capacity=required;
			break;
		}
		capacity*=2U;
	}
	if(unlikely(capacity>SIZE_MAX/sizeof(*routes)))RET(EOVERFLOW);
	if(unlikely(!(routes=zalloc(capacity*sizeof(*routes)))))RET(ENOMEM);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized))r=ENODEV;
	else if(pipeline->route_capacity>=required)r=EALREADY;
	else if(pipeline->route_capacity>=capacity)r=EAGAIN;
	else{
		if(pipeline->route_count)
			memcpy(routes,pipeline->routes,pipeline->route_count*sizeof(*routes));
		old_routes=pipeline->routes;
		pipeline->routes=routes,pipeline->route_capacity=capacity;
		routes=NULL;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	if(!r)free(old_routes);
	free(routes);
	if(r==EALREADY)return 0;
	if(r==EAGAIN){
		r=0;
		goto retry;
	}
	return r;
}

int display_pipeline_route_add(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
){
	display_pipeline*pipeline=plane?plane->pipeline:NULL;
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!crtc||!encoder))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(!display_pipeline_objects_registered_locked(pipeline,plane,crtc,encoder)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	for(size_t i=0;i<pipeline->route_count;i++)
		if(display_pipeline_route_equal(&pipeline->routes[i],plane,crtc,encoder)){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(EEXIST);
		}
	if(unlikely(pipeline->route_count==SIZE_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->route_count>=pipeline->route_capacity){
		required=pipeline->route_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_routes_reserve(pipeline,required))!=0)return r;
		goto retry;
	}
	pipeline->routes[pipeline->route_count++]=(display_pipeline_route){
		.plane=plane,
		.crtc=crtc,
		.encoder=encoder,
	};
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_pipeline_route_remove(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
){
	display_pipeline*pipeline=plane?plane->pipeline:NULL;
	size_t index;
	uintn_t flags;
	if(unlikely(!pipeline||!crtc||!encoder))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(crtc->pipeline!=pipeline||encoder->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EINVAL);
	}
	for(size_t i=0;i<pipeline->output_count;i++)if(
		pipeline->outputs[i]->plane==plane&&pipeline->outputs[i]->crtc==crtc&&
		pipeline->outputs[i]->encoder==encoder
	){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(index=0;index<pipeline->route_count;index++)
		if(display_pipeline_route_equal(&pipeline->routes[index],plane,crtc,encoder))
			break;
	if(index==pipeline->route_count){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENOENT);
	}
	for(size_t i=index+1U;i<pipeline->route_count;i++)
		pipeline->routes[i-1U]=pipeline->routes[i];
	memzero(&pipeline->routes[--pipeline->route_count],sizeof(pipeline->routes[0]));
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

void display_pipeline_routes_remove_object_locked(
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	display_encoder*encoder
){
	for(size_t index=0;index<pipeline->route_count;){
		display_pipeline_route*route=&pipeline->routes[index];
		bool remove=(plane&&route->plane==plane)||(crtc&&route->crtc==crtc)||
			(encoder&&route->encoder==encoder);
		if(!remove){
			index++;
			continue;
		}
		for(size_t i=index+1U;i<pipeline->route_count;i++)
			pipeline->routes[i-1U]=pipeline->routes[i];
		memzero(&pipeline->routes[--pipeline->route_count],sizeof(pipeline->routes[0]));
	}
}
