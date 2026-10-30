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
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/display/display.h>
#include"bridge-chain.h"
#include"pipeline-private.h"

#define DISPLAY_PIPELINE_INITIAL_CAPACITY 8U

int display_pipeline_init(display_pipeline*pipeline,device*dev,const char*name){
	if(unlikely(!pipeline||!dev||!name||!*name))RET(EINVAL);
	memzero(pipeline,sizeof(*pipeline));
	pipeline->dev=dev,pipeline->name=name,pipeline->initialized=true;
	spinlock_init(&pipeline->lock);
	return 0;
}

int display_pipeline_reserve(display_pipeline*pipeline,size_t required){
	display_plane**planes=NULL,**old_planes;
	display_crtc**crtcs=NULL,**old_crtcs;
	display_encoder**encoders=NULL,**old_encoders;
	display_connector**connectors=NULL,**old_connectors;
	display_bridge**bridges=NULL,**old_bridges;
	display_output**outputs=NULL,**old_outputs;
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
	if(pipeline->registry_capacity>=required){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return 0;
	}
	capacity=pipeline->registry_capacity?:DISPLAY_PIPELINE_INITIAL_CAPACITY;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){
			capacity=required;
			break;
		}
		capacity*=2U;
	}
	if(unlikely(capacity>SIZE_MAX/sizeof(*planes)))RET(EOVERFLOW);
	planes=zalloc(capacity*sizeof(*planes));
	crtcs=zalloc(capacity*sizeof(*crtcs));
	encoders=zalloc(capacity*sizeof(*encoders));
	connectors=zalloc(capacity*sizeof(*connectors));
	bridges=zalloc(capacity*sizeof(*bridges));
	outputs=zalloc(capacity*sizeof(*outputs));
	if(unlikely(!planes||!crtcs||!encoders||!connectors||!bridges||!outputs)){
		r=ENOMEM;
		goto out;
	}
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized))r=ENODEV;
	else if(pipeline->registry_capacity>=required)r=EALREADY;
	else if(pipeline->registry_capacity>=capacity)r=EAGAIN;
	else{
		if(pipeline->plane_count)memcpy(planes,pipeline->planes,pipeline->plane_count*sizeof(*planes));
		if(pipeline->crtc_count)memcpy(crtcs,pipeline->crtcs,pipeline->crtc_count*sizeof(*crtcs));
		if(pipeline->encoder_count)memcpy(encoders,pipeline->encoders,pipeline->encoder_count*sizeof(*encoders));
		if(pipeline->connector_count)memcpy(connectors,pipeline->connectors,pipeline->connector_count*sizeof(*connectors));
		if(pipeline->bridge_count)memcpy(bridges,pipeline->bridges,pipeline->bridge_count*sizeof(*bridges));
		if(pipeline->output_count)memcpy(outputs,pipeline->outputs,pipeline->output_count*sizeof(*outputs));
		old_planes=pipeline->planes,old_crtcs=pipeline->crtcs;
		old_encoders=pipeline->encoders,old_connectors=pipeline->connectors;
		old_bridges=pipeline->bridges,old_outputs=pipeline->outputs;
		pipeline->planes=planes,pipeline->crtcs=crtcs;
		pipeline->encoders=encoders,pipeline->connectors=connectors;
		pipeline->bridges=bridges,pipeline->outputs=outputs;
		pipeline->registry_capacity=capacity;
		planes=NULL,crtcs=NULL,encoders=NULL,connectors=NULL;
		bridges=NULL,outputs=NULL;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	if(!r){
		free(old_planes),free(old_crtcs),free(old_encoders);
		free(old_connectors),free(old_bridges),free(old_outputs);
	}
out:
	free(planes),free(crtcs),free(encoders),free(connectors),free(bridges),free(outputs);
	if(r==EALREADY)return 0;
	if(r==EAGAIN){
		r=0;
		goto retry;
	}
	return r;
}

int display_pipeline_deinit(display_pipeline*pipeline){
	display_plane**planes;
	display_crtc**crtcs;
	display_encoder**encoders;
	display_connector**connectors;
	display_bridge**bridges;
	display_output**outputs;
	display_pipeline_route*routes;
	uintn_t flags;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EINVAL);
	}
	if(
		pipeline->plane_count||pipeline->crtc_count||pipeline->encoder_count||
		pipeline->connector_count||pipeline->bridge_count||pipeline->output_count||
		pipeline->route_count
	){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	planes=pipeline->planes,crtcs=pipeline->crtcs;
	encoders=pipeline->encoders,connectors=pipeline->connectors;
	bridges=pipeline->bridges,outputs=pipeline->outputs;
	routes=pipeline->routes;
	pipeline->planes=NULL,pipeline->crtcs=NULL,pipeline->encoders=NULL;
	pipeline->connectors=NULL,pipeline->bridges=NULL,pipeline->outputs=NULL;
	pipeline->registry_capacity=0;
	pipeline->routes=NULL,pipeline->route_count=0,pipeline->route_capacity=0;
	pipeline->initialized=false,pipeline->dev=NULL,pipeline->name=NULL;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	free(planes),free(crtcs),free(encoders),free(connectors),free(bridges),free(outputs);
	free(routes);
	return 0;
}

int display_plane_register(display_pipeline*pipeline,display_plane*plane){
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!plane||!plane->dev||!plane->ops||!plane->ops->commit))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(plane->pipeline&&plane->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->plane_count;i++)if(pipeline->planes[i]==plane){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	if(unlikely(pipeline->plane_count==SIZE_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->plane_count>=pipeline->registry_capacity){
		required=pipeline->plane_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_reserve(pipeline,required))!=0)return r;
		goto retry;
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
	display_pipeline_routes_remove_object_locked(pipeline,plane,NULL,NULL);
	for(size_t i=index+1U;i<pipeline->plane_count;i++)
		pipeline->planes[i-1U]=pipeline->planes[i];
	pipeline->planes[--pipeline->plane_count]=NULL;
	plane->pipeline=NULL,plane->possible_crtcs=0;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_crtc_register(display_pipeline*pipeline,display_crtc*crtc){
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!crtc||!crtc->dev||!crtc->ops))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(crtc->pipeline&&crtc->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(crtc->primary&&crtc->primary->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	for(size_t i=0;i<pipeline->crtc_count;i++)if(pipeline->crtcs[i]==crtc){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	if(unlikely(pipeline->crtc_count>UINT_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->crtc_count>=pipeline->registry_capacity){
		required=pipeline->crtc_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_reserve(pipeline,required))!=0)return r;
		goto retry;
	}
	crtc->pipeline=pipeline,crtc->index=(unsigned)pipeline->crtc_count;
	pipeline->crtcs[pipeline->crtc_count++]=crtc;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

static uint32_t display_remove_mask_bit(uint32_t value,unsigned bit){
	uint32_t lower=bit?value&((uint32_t)BIT(bit)-1U):0;
	uint32_t upper=bit+1U<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS?value>>(bit+1U):0;
	return lower|(upper<<bit);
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
	display_pipeline_routes_remove_object_locked(pipeline,NULL,crtc,NULL);
	if(index<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS){
		for(size_t i=0;i<pipeline->plane_count;i++)
			pipeline->planes[i]->possible_crtcs=display_remove_mask_bit(pipeline->planes[i]->possible_crtcs,(unsigned)index);
		for(size_t i=0;i<pipeline->encoder_count;i++)
			pipeline->encoders[i]->possible_crtcs=display_remove_mask_bit(pipeline->encoders[i]->possible_crtcs,(unsigned)index);
	}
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
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!encoder||!encoder->dev||!encoder->ops))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(encoder->pipeline&&encoder->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->encoder_count;i++)if(pipeline->encoders[i]==encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	if(unlikely(pipeline->encoder_count>UINT_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->encoder_count>=pipeline->registry_capacity){
		required=pipeline->encoder_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_reserve(pipeline,required))!=0)return r;
		goto retry;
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
	display_pipeline_routes_remove_object_locked(pipeline,NULL,NULL,encoder);
	if(index<DISPLAY_PIPELINE_LEGACY_ROUTE_BITS)for(size_t i=0;i<pipeline->crtc_count;i++)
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
	size_t required,bridge_count;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!connector||!connector->dev||!connector->ops))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(connector->pipeline&&connector->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(connector->encoder&&connector->encoder->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if((r=display_bridge_chain_count(connector->bridge,&bridge_count))!=0){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		return r;
	}
	display_bridge*bridge=connector->bridge;
	for(size_t i=0;i<bridge_count;i++,bridge=bridge->next){
		if(bridge->pipeline&&bridge->pipeline!=pipeline){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(EBUSY);
		}
	}
	for(size_t i=0;i<pipeline->connector_count;i++)
		if(pipeline->connectors[i]==connector){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			RET(EEXIST);
		}
	if(unlikely(pipeline->connector_count>UINT_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->connector_count>=pipeline->registry_capacity){
		required=pipeline->connector_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_reserve(pipeline,required))!=0)return r;
		goto retry;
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
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline||!bridge||!bridge->dev||!bridge->ops))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(unlikely(!pipeline->initialized)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(ENODEV);
	}
	if(bridge->pipeline&&bridge->pipeline!=pipeline){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	if(bridge->next){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->bridge_count;i++)if(pipeline->bridges[i]==bridge){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EEXIST);
	}
	if(unlikely(pipeline->bridge_count==SIZE_MAX)){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EOVERFLOW);
	}
	if(pipeline->bridge_count>=pipeline->registry_capacity){
		required=pipeline->bridge_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if((r=display_pipeline_reserve(pipeline,required))!=0)return r;
		goto retry;
	}
	bridge->pipeline=pipeline;
	pipeline->bridges[pipeline->bridge_count++]=bridge;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return 0;
}

int display_bridge_unregister(display_bridge*bridge){
	display_pipeline*pipeline=bridge?bridge->pipeline:NULL;
	size_t index,count;
	uintn_t flags;
	int r;
	if(unlikely(!pipeline))RET(EINVAL);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(bridge->encoder){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->connector_count;i++){
		display_bridge*head=pipeline->connectors[i]->bridge;
		if((r=display_bridge_chain_count(head,&count))!=0){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			return r;
		}
		display_bridge*it=head;
		for(size_t depth=0;depth<count;depth++,it=it->next){
			if(it==bridge){
				spinlock_unlock_irqrestore(&pipeline->lock,flags);
				RET(EBUSY);
			}
		}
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
	display_encoder*encoder;
	uintn_t flags;
	if(unlikely(!pipeline))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(!pipeline->initialized||encoder_index>=pipeline->encoder_count)goto out;
	encoder=pipeline->encoders[encoder_index];
	for(size_t i=0;i<pipeline->crtc_count;i++)if(display_pipeline_encoder_route_valid_locked(
		pipeline,pipeline->crtcs[i],encoder
	)){
		result=pipeline->crtcs[i];
		break;
	}
out:
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return result;
}

display_plane*display_plane_find_crtc(display_pipeline*pipeline,unsigned crtc_index){
	display_plane*result=NULL;
	display_crtc*crtc;
	uintn_t flags;
	if(unlikely(!pipeline))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(!pipeline->initialized||crtc_index>=pipeline->crtc_count)goto out;
	crtc=pipeline->crtcs[crtc_index];
	for(size_t i=0;i<pipeline->plane_count;i++)if(display_pipeline_plane_route_valid_locked(
		pipeline,pipeline->planes[i],crtc
	)){
		result=pipeline->planes[i];
		break;
	}
out:
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return result;
}

static void display_crtc_frame_event(display_crtc*crtc,display_frame_source source,bool done){
	display_pipeline*pipeline=crtc?crtc->pipeline:NULL;
	if(!pipeline||!pipeline->initialized)return;
	uint64_t now=display_frame_now_ns();
	uintn_t flags=spinlock_lock_irqsave(&pipeline->lock);
	for(size_t i=0;i<pipeline->output_count;i++){
		display_output*output=pipeline->outputs[i];
		if(!output||!output->registered||output->unregistering||output->crtc!=crtc)continue;
		if(done)display_frame_done(output->dev,now,0);
		else display_frame_tick(output->dev,source,now);
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
}

void display_crtc_handle_vblank(display_crtc*crtc){
	if(unlikely(!crtc||!crtc->pipeline||!crtc->pipeline->initialized))return;
	__atomic_add_fetch(&crtc->vblank_count,1,__ATOMIC_RELAXED);
	display_crtc_frame_event(crtc,DISPLAY_FRAME_VBLANK,false);
}

void display_crtc_handle_te(display_crtc*crtc){
	if(unlikely(!crtc||!crtc->pipeline||!crtc->pipeline->initialized))return;
	__atomic_add_fetch(&crtc->vblank_count,1,__ATOMIC_RELAXED);
	display_crtc_frame_event(crtc,DISPLAY_FRAME_TE,false);
}

void display_crtc_handle_frame_done(display_crtc*crtc){
	display_crtc_frame_event(crtc,DISPLAY_FRAME_NONE,true);
}

uint64_t display_crtc_vblank_count(const display_crtc*crtc){
	if(unlikely(!crtc))return 0;
	return __atomic_load_n(&crtc->vblank_count,__ATOMIC_RELAXED);
}

int display_bridge_attach(display_encoder*encoder,display_bridge*bridge){
	display_bridge**chain=NULL;
	bool*claimed=NULL;
	display_bridge*it;
	display_pipeline*pipeline;
	size_t count,capacity=0;
	uintn_t flags;
	int r=0;
	if(unlikely(!encoder||!bridge||!(pipeline=encoder->pipeline)||
		encoder->pipeline!=bridge->pipeline))RET(EINVAL);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if((r=display_bridge_chain_count(bridge,&count))!=0){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		goto out;
	}
	if(count>capacity){
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if(unlikely(count>SIZE_MAX/sizeof(*chain))){
			r=EOVERFLOW;
			goto out;
		}
		free(chain),free(claimed);
		chain=malloc(count*sizeof(*chain));
		claimed=zalloc(count*sizeof(*claimed));
		if(unlikely(!chain||!claimed)){
			r=ENOMEM;
			goto out;
		}
		capacity=count;
		goto retry;
	}
	it=bridge;
	for(size_t depth=0;depth<count;depth++,it=it->next){
		bool registered=false;
		for(size_t i=0;i<pipeline->bridge_count;i++)
			if(pipeline->bridges[i]==it){
				registered=true;
				break;
			}
		if(unlikely(!registered||(it->encoder&&it->encoder!=encoder))){
			spinlock_unlock_irqrestore(&pipeline->lock,flags);
			r=registered?EBUSY:ENODEV;
			goto out;
		}
		chain[depth]=it;
		claimed[depth]=it->encoder==NULL;
	}
	for(size_t i=0;i<count;i++)chain[i]->encoder=encoder;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	for(size_t attached=0;attached<count;attached++)if(
		chain[attached]->ops&&chain[attached]->ops->attach&&
		(r=chain[attached]->ops->attach(chain[attached],encoder))!=0
	){
		flags=spinlock_lock_irqsave(&pipeline->lock);
		for(size_t i=0;i<count;i++)if(claimed[i]&&chain[i]->encoder==encoder)
			chain[i]->encoder=NULL;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		goto out;
	}
out:
	free(chain),free(claimed);
	return r;
}
