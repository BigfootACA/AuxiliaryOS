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
#include"output-private.h"
#include"../core/bridge-chain.h"
#include"../core/pipeline-private.h"
#include<kernel/core/log.h>

static int display_output_validate_locked(display_output*output){
	display_pipeline*pipeline=output->pipeline;
	display_bridge*bridge;
	size_t required,bridge_count;
	bool invalid;
	int r;
	invalid=!pipeline->initialized||!output->dev||output->dev->data!=output||
		!output->plane||!output->crtc||!output->encoder||!output->connector||
		output->registered;
	if(unlikely(invalid))RET(EINVAL);
	if (output->mode_count) {
		if (!output->timings || !output->modes ||
		    output->current_mode >= output->mode_count)
			return EINVAL;
	} else if (output->timings || output->modes || output->current_mode ||
		   output->active || output->scanout ||
		   (output->connector->status != DISPLAY_CONNECTOR_STATUS_DISCONNECTED &&
		    !output->connector->require_modes)) {
		return EINVAL;
	}
	for(size_t i=0;i<output->mode_count;i++){
		if((r=display_output_timing_check(&output->timings[i]))!=0)return r;
		if((r=display_mode_required_size(&output->modes[i],&required))!=0)return r;
		invalid=output->modes[i].id!=output->timings[i].id||
			output->modes[i].width!=output->timings[i].hdisplay||
			output->modes[i].height!=output->timings[i].vdisplay;
		if(unlikely(invalid))RET(EINVAL);
		for(size_t j=0;j<i;j++)if(output->timings[j].id==output->timings[i].id)
			RET(EEXIST);
	}
	invalid=output->plane->pipeline!=pipeline||output->crtc->pipeline!=pipeline||
		output->encoder->pipeline!=pipeline||output->connector->pipeline!=pipeline;
	if(unlikely(invalid))RET(ENODEV);
	invalid=output->crtc->index>=pipeline->crtc_count||
		output->encoder->index>=pipeline->encoder_count||
		output->connector->index>=pipeline->connector_count||
		pipeline->crtcs[output->crtc->index]!=output->crtc||
		pipeline->encoders[output->encoder->index]!=output->encoder||
		pipeline->connectors[output->connector->index]!=output->connector;
	if(unlikely(invalid))RET(ENODEV);
	invalid=output->crtc->primary!=output->plane||!display_pipeline_route_valid_locked(
		output->plane,output->crtc,output->encoder
	);
	if(unlikely(invalid))RET(EINVAL);
	if(output->connector->encoder&&output->connector->encoder!=output->encoder)
		RET(EBUSY);
	if((r=display_bridge_chain_count(output->connector->bridge,&bridge_count))!=0)return r;
	bridge=output->connector->bridge;
	for(size_t i=0;i<bridge_count;i++,bridge=bridge->next){
		if(unlikely(bridge->pipeline!=pipeline))RET(ENODEV);
		if(bridge->encoder&&bridge->encoder!=output->encoder)RET(EBUSY);
	}
	for(size_t i=0;i<pipeline->output_count;i++){
		display_output*registered=pipeline->outputs[i];
		if(registered==output)RET(EEXIST);
		if(
			registered->plane==output->plane||registered->crtc==output->crtc||
			registered->encoder==output->encoder||registered->connector==output->connector
		)RET(EBUSY);
	}
	return 0;
}

int display_output_register(display_output*output){
	display_pipeline*pipeline;
	size_t required;
	uintn_t flags;
	int r;
	if(unlikely(!output||!(pipeline=output->pipeline)))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
retry:
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if((r=display_output_validate_locked(output))==0&&pipeline->output_count>=pipeline->registry_capacity){
		if(unlikely(pipeline->output_count==SIZE_MAX))r=EOVERFLOW;
		else required=pipeline->output_count+1U;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
		if(r){
			mutex_unlock(&output->present_check_lock);
			return r;
		}
		r=display_pipeline_reserve(pipeline,required);
		if(r!=0){
			mutex_unlock(&output->present_check_lock);
			return r;
		}
		goto retry;
	}
	if(!r){
		output->connector->encoder=output->encoder;
		output->index=pipeline->output_count;
		output->registered=true,output->unregistering=false;
		atomic_set(&output->references,1);
		output->generation++;
		pipeline->outputs[pipeline->output_count++]=output;
		pipeline->output_generation++;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	mutex_unlock(&output->present_check_lock);
	return r;
}

int display_output_unregister_locked(display_output*output){
	display_pipeline*pipeline;
	display_connector*connector;
	display_encoder*encoder;
	display_bridge*bridge;
	size_t index,bridge_count=0;
	uintn_t flags;
	int r=0;
	if(unlikely(!output||!(pipeline=output->pipeline)))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(index=0;index<pipeline->output_count&&pipeline->outputs[index]!=output;index++);
	if(!output->registered||index==pipeline->output_count)r=ENOENT;
	else if (output->link_updating || output->active || output->hardware_composed ||
		 (output->crtc && output->crtc->enabled) ||
		 (output->encoder && output->encoder->enabled) ||
		 output->display.registered)
		r = EBUSY;
	else if(atomic_read(&output->references)!=1)r=EBUSY;
	else{
		connector=output->connector,encoder=output->encoder;
		bridge=connector?connector->bridge:NULL;
		if((r=display_bridge_chain_count(bridge,&bridge_count))==0){
			for(size_t i=index+1U;i<pipeline->output_count;i++){
				pipeline->outputs[i-1U]=pipeline->outputs[i];
				pipeline->outputs[i-1U]->index=i-1U;
				pipeline->outputs[i-1U]->generation++;
			}
			pipeline->outputs[--pipeline->output_count]=NULL;
			pipeline->output_generation++;
			if(connector&&connector->encoder==encoder)connector->encoder=NULL;
			for(size_t i=0;i<bridge_count;i++,bridge=bridge->next)
				if(bridge->encoder==encoder)bridge->encoder=NULL;
			output->registered=false,output->unregistering=false;
			output->index=0;
			output->generation++;
			atomic_set(&output->references,0);
		}
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	mutex_unlock(&output->present_check_lock);
	return r;
}

int display_output_begin_unregister_locked(display_output*output){
	display_pipeline*pipeline=output->pipeline;
	size_t index;
	uintn_t flags;
	int r=0;
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	for(index=0;index<pipeline->output_count&&pipeline->outputs[index]!=output;index++);
	if(!output->registered||index==pipeline->output_count)r=ENOENT;
	else if (output->unregistering || output->link_updating ||
		 atomic_read(&output->references) != 1)
		r = EBUSY;
	else output->unregistering=true;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	mutex_unlock(&output->present_check_lock);
	return r;
}

void display_output_cancel_unregister_locked(display_output*output){
	display_pipeline*pipeline=output->pipeline;
	uintn_t flags;
	if(unlikely(!pipeline))return;
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(output->registered)output->unregistering=false;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	mutex_unlock(&output->present_check_lock);
}

int display_output_unregister(display_output*output){
	int r;
	if(unlikely(!output||!output->pipeline))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	r=display_output_unregister_locked(output);
	mutex_unlock(&output->commit_lock);
	return r;
}

size_t display_pipeline_output_count(display_pipeline*pipeline){
	size_t count=0;
	uintn_t flags;
	if(unlikely(!pipeline))return 0;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->initialized)count=pipeline->output_count;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return count;
}

uint64_t display_pipeline_output_generation(display_pipeline*pipeline){
	uint64_t generation=0;
	uintn_t flags;
	if(unlikely(!pipeline))return 0;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->initialized)generation=pipeline->output_generation;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return generation;
}

display_output*display_pipeline_output_get(display_pipeline*pipeline,size_t index){
	display_output*output=NULL;
	uintn_t flags;
	if(unlikely(!pipeline))return NULL;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(pipeline->initialized&&index<pipeline->output_count){
		output=pipeline->outputs[index];
		if(output&&output->registered&&!output->unregistering)
			atomic_inc(&output->references);
		else output=NULL;
	}
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return output;
}

void display_output_put(display_output*output){
	uintn_t references;
	if(unlikely(!output))return;
	references=__atomic_load_n(&output->references.counter,__ATOMIC_ACQUIRE);
	do{
		if(unlikely(references<=1))return;
	}while(!__atomic_compare_exchange_n(
		&output->references.counter,&references,references-1,false,
		__ATOMIC_RELEASE,__ATOMIC_ACQUIRE
	));
}

int display_output_get_info(display_output*output,display_output_info*info){
	int r=0;
	if(unlikely(!output||!info))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if (unlikely(!output->registered || !output->pipeline ||
	    (output->mode_count && output->current_mode >= output->mode_count)))
		r = ENODEV;
	else *info=(display_output_info){
		.dev=output->dev,
		.name=output->connector->name,
		.timing = output->mode_count ? output->timings[output->current_mode] :
			(display_timing) { 0 },
		.mode = output->mode_count ? output->modes[output->current_mode] :
			(display_mode) { 0 },
		.index=output->index,
		.mode_count=output->mode_count,
		.current_mode=output->current_mode,
		.crtc_index=output->crtc->index,
		.encoder_index=output->encoder->index,
		.connector_index=output->connector->index,
		.connector_type=output->connector->type,
		.connector_status=output->connector->status,
		.generation=output->generation,
		.registered=output->registered,
		.active=output->active,
		.hardware_composed=output->hardware_composed,
	};
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_mode_get(display_output*output,size_t index,display_timing*timing,display_mode*mode){
	int r=0;
	if(unlikely(!output||(!timing&&!mode)))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if(unlikely(!output->registered||index>=output->mode_count))r=ERANGE;
	else{
		if(timing)*timing=output->timings[index];
		if(mode)*mode=output->modes[index];
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_output_bridge_append_locked(display_output*output,display_bridge*bridge){
	display_bridge**link;
	display_pipeline*pipeline=output->pipeline;
	size_t count;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if((r=display_bridge_chain_count(output->connector->bridge,&count))!=0)goto out;
	link=&output->connector->bridge;
	for(size_t i=0;i<count;i++,link=&(*link)->next)
		if(*link==bridge){
			r=EEXIST;
			break;
		}
	if(!r)*link=bridge;
out:
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return r;
}

static int display_output_bridge_remove_locked(
	display_output*output,display_bridge*bridge,display_bridge**previous,
	display_bridge**next
){
	display_bridge*prev=NULL,*it;
	display_pipeline*pipeline=output->pipeline;
	size_t count;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if((r=display_bridge_chain_count(output->connector->bridge,&count))!=0)goto out;
	it=output->connector->bridge;
	for(size_t i=0;i<count&&it!=bridge;i++,it=it->next)prev=it;
	if(!it)r=ENOENT;
	else{
		*next=bridge->next;
		if(prev)prev->next=*next;
		else output->connector->bridge=*next;
		bridge->next=NULL;
		if(bridge->encoder==output->encoder)bridge->encoder=NULL;
		*previous=prev;
	}
out:
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
	return r;
}

static void display_output_bridge_restore_locked(
	display_output*output,display_bridge*bridge,display_bridge*previous,
	display_bridge*next
){
	display_pipeline*pipeline=output->pipeline;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	bridge->next=next;
	if(previous)previous->next=bridge;
	else output->connector->bridge=bridge;
	bridge->encoder=output->encoder;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
}

static void display_output_bridge_release_locked(display_output*output,display_bridge*bridge){
	display_pipeline*pipeline=output->pipeline;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&pipeline->lock);
	if(bridge->encoder==output->encoder)bridge->encoder=NULL;
	spinlock_unlock_irqrestore(&pipeline->lock,flags);
}

int display_bridge_attach_output(display_output*output,display_bridge*bridge){
	display_pipeline*pipeline;
	display_bridge*previous=NULL,*next=NULL;
	bool linked=false,was_active=false;
	size_t mode=0;
	int r,rollback,cleanup;
	if(unlikely(!output||!bridge||!(pipeline=output->pipeline)||bridge->pipeline||bridge->next))RET(EINVAL);
	if((r=display_bridge_register(pipeline,bridge))!=0)return r;
	if((r=mutex_lock(&output->commit_lock))!=0)goto fail_registered;
	if(unlikely(
		!output->registered || output->unregistering || output->link_updating ||
		output->pipeline != pipeline ||
		!output->connector||!output->encoder||output->current_mode>=output->mode_count
	)){
		r=ENODEV;
		goto fail_locked;
	}
	was_active=output->active,mode=output->current_mode;
	if(was_active&&(r=display_output_bridge_mode_valid(bridge,&output->timings[mode]))!=0)
		goto fail_locked;
	if (was_active) {
		r = display_output_disable_locked(output);
		if (r)
			goto fail_locked;
	}
	if((r=display_output_bridge_append_locked(output,bridge))!=0)goto fail_restore;
	linked=true;
	if((r=display_bridge_attach(output->encoder,bridge))!=0)goto fail_linked;
	if (was_active) {
		r = display_output_enable_locked(output, mode);
		if (r) {
			if (output->crtc->enabled || output->encoder->enabled) {
				mutex_unlock(&output->commit_lock);
				return r;
			}
			goto fail_attached;
		}
	}
	output->generation++;
	mutex_unlock(&output->commit_lock);
	return 0;
fail_attached:
	display_output_bridge_release_locked(output,bridge);
fail_linked:
	if(linked)(void)display_output_bridge_remove_locked(output,bridge,&previous,&next);
fail_restore:
	if(was_active&&(rollback=display_output_enable_locked(output,mode))!=0)
		dev_error(output->dev,"failed to restore output after bridge attach: %s",strerror(rollback));
fail_locked:
	mutex_unlock(&output->commit_lock);
fail_registered:
	cleanup=display_bridge_unregister(bridge);
	if(cleanup)dev_error(bridge->dev,"failed to unregister rejected display bridge: %s",strerror(cleanup));
	return r;
}

int display_bridge_detach_output(display_output*output,display_bridge*bridge){
	display_pipeline*pipeline;
	display_bridge*previous=NULL,*next=NULL;
	bool was_active;
	size_t mode;
	int r,rollback;
	if(unlikely(!output||!bridge||!(pipeline=output->pipeline)))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if(unlikely(
		!output->registered || output->unregistering || output->link_updating ||
		output->pipeline != pipeline ||
		!output->connector||!output->encoder||bridge->pipeline!=pipeline||
		bridge->encoder!=output->encoder||output->current_mode>=output->mode_count
	)){
		r=EINVAL;
		goto out;
	}
	was_active=output->active,mode=output->current_mode;
	if (was_active) {
		r = display_output_disable_locked(output);
		if (r)
			goto out;
	}
	if((r=display_output_bridge_remove_locked(output,bridge,&previous,&next))!=0)goto restore_active;
	if (was_active) {
		r = display_output_enable_locked(output, mode);
		if (r) {
			if (output->crtc->enabled || output->encoder->enabled)
				goto out;
			goto restore_bridge;
		}
	}
	if((r=display_bridge_unregister(bridge))!=0){
		if (was_active) {
			int stop = display_output_disable_locked(output);

			if (stop) {
				r = stop;
				goto out;
			}
		}
		goto restore_bridge;
	}
	output->generation++;
	mutex_unlock(&output->commit_lock);
	return 0;
restore_bridge:
	display_output_bridge_restore_locked(output,bridge,previous,next);
restore_active:
	if(was_active&&(rollback=display_output_enable_locked(output,mode))!=0)
		dev_error(output->dev,"failed to restore output after bridge detach: %s",strerror(rollback));
out:
	mutex_unlock(&output->commit_lock);
	return r;
}
