/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"display-core.h"
#include<kernel/task/task.h>

static void display_layer_free(display_layer*layer){
	free(layer->overlay_under);
	gfx_bo_put(layer->bo);
	free(layer);
}

static void display_layer_put(display_layer*layer){
	if(layer&&atomic_dec_and_test(&layer->references))display_layer_free(layer);
}

void display_layer_screen_release(screen*scr){
	display_layer*layer;
	if(!scr)return;
	layer=container_of(scr,display_layer,screen);
	atomic_dec(&layer->display->screen_references);
	display_layer_put(layer);
}

static int display_layer_flush_output(display_device*display){
	unsigned spins=0;
	int r;
	if(unlikely(!display||!display->dev))RET(ENODEV);
	for(;;){
		r=screen_flush(&display->screen);
		if(r!=EBUSY||!sched_is_enabled()||spins++>=64U)break;
		task_yield();
	}
	return r;
}

static bool display_layer_id_exists_locked(display_device*display,uint32_t id){
	for(display_layer*layer=display->layers;layer;layer=layer->next)
		if(layer->id==id)return true;
	return false;
}

static int display_layer_allocate_id_locked(display_device*display,uint32_t requested,uint32_t*assigned){
	if(requested!=DISPLAY_LAYER_ID_AUTO){
		if(display_layer_id_exists_locked(display,requested))RET(EEXIST);
		*assigned=requested;
		RET(0);
	}
	if(unlikely(display->layer_count>=UINT32_MAX))RET(ENOSPC);
	for(size_t attempt=0;attempt<=display->layer_count;attempt++){
		uint32_t candidate=display->next_layer_id++;
		if(candidate==DISPLAY_LAYER_ID_AUTO)candidate=display->next_layer_id++;
		if(!display_layer_id_exists_locked(display,candidate)){
			*assigned=candidate;
			RET(0);
		}
	}
	RET(ENOSPC);
}

static int display_layer_prepare_cpu(screen*scr){
	return gfx_bo_cpu_acquire(((display_layer*)scr)->bo);
}

static int display_layer_check_allocation(
	const display_device*display,const display_layer*layer,
	const display_layer_state*state,size_t width,size_t height,bool primary,
	const void*owner
){
	area safe;
	if(!display||!state)return EINVAL;
	(void)owner;
	if(primary||(layer&&layer->primary))return 0;
	if(display_safe_area_empty(&display->safe_area))return 0;
	if(width>UINT32_MAX||height>UINT32_MAX)return EOVERFLOW;
	if(display_safe_area_content_rect(&display->safe_area,
		(uint32_t)display->screen.width,(uint32_t)display->screen.height,&safe)!=0)return ENOSPC;
	if(state->x<0||state->y<0||
		(uint64_t)state->x+width>safe.d.x||
		(uint64_t)state->y+height>safe.d.y||
		state->x<(int64_t)safe.s.x||state->y<(int64_t)safe.s.y)return EACCES;
	return 0;
}

static int display_layer_create_owned_int(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner,bool primary,
	display_layer_storage_changed_fn storage_changed,gfx_bo*bo
){
	int r=0;
	area full={{0,0},{width,height}};
	display_layer_state initial;
	uintn_t flags,layer_flags,primary_flags;
	display_layer*layer,*notify=NULL,*primary_layer=NULL;
	display_device*display=display_from_device(dev);
	bool hardware=primary&&display_hardware_layers(display);
	if(result)*result=NULL;
	if(unlikely(!display||!result||!buffer||!buffer_length||!state||(uint64_t)width>SIZE_MAX||(uint64_t)height>SIZE_MAX))RET(EINVAL);
	/* INT32_MIN is the reserved, single-owner background plane. */
	if(unlikely(state->z==INT32_MIN&&!owner))RET(EPERM);
	if(unlikely(primary&&(state->z!=INT32_MIN||!owner||display_hardware_layers(display))))RET(EINVAL);
	initial=*state;
	if((r=display_layer_geometry_normalize(&initial.geometry,width,height))!=0)
		return r;
	if(unlikely(!(layer=zalloc(sizeof(*layer)))))RET(ENOMEM);
	if((r=screen_init(
		&layer->screen,buffer,buffer_length,width,height,stride,format
	))!=0)goto fail;
	layer->screen.release=display_layer_screen_release;
	layer->screen.prepare_cpu=display_layer_prepare_cpu;
	atomic_init(&layer->references);
	atomic_set(&layer->references,1);
	layer->display=display,layer->id=id,layer->owner=owner;
	layer->state=initial;
	layer->surface_generation=layer->screen.generation;
	layer->bo=bo;
	gfx_bo_get(bo);
	if(primary){
		layer->primary=true,layer->fallback_buffer=buffer;
		layer->fallback_length=buffer_length;
		layer->scanout_buffer=display->screen.buffer;
		layer->scanout_length=display->screen.buffer_size;
		layer->storage_changed=storage_changed;
	}
	layer->screen.owner=dev,layer->screen.flush=display_layer_screen_flush;
	layer->screen.idle=display_layer_idle;
	layer->screen.flush_complete=display_layer_screen_flushed;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(display->screen.changing||display->screen.flushing||display->composing))r=EBUSY;
	else if(unlikely(hardware))r=EINVAL;
	else if((r=display_layer_check_allocation(display,NULL,state,width,height,primary,owner))!=0){}
	else if(unlikely(display->next_layer_sequence==UINT64_MAX))r=EOVERFLOW;
	else if((r=display_layer_allocate_id_locked(display,id,&layer->id))==0)
		for(display_layer*current=display->layers;current;current=current->next)
			if(initial.z==INT32_MIN&&current->state.z==INT32_MIN){
				r=EBUSY;
				break;
			}
	if(!r){
		primary_layer=display_primary_locked(display);
		if(primary&&primary_layer)r=EBUSY;
		else if(!primary&&primary_layer&&primary_layer->direct){
			primary_flags=spinlock_lock_irqsave(&primary_layer->screen.lock);
			r=display_primary_switch_locked(display,primary_layer,false);
			spinlock_unlock_irqrestore(&primary_layer->screen.lock,primary_flags);
			if(!r)notify=primary_layer;
		}
	}
	if(!r){
		r=display_damage_layer_locked(display,layer,&full);
	}
	if(!r){
		layer->sequence=display->next_layer_sequence++;
		layer->next=display->layers,display->layers=layer;
		display->layer_count++,display->layers_managed=true;
		layer->registered=true;
		if(primary&&display_primary_eligible_locked(display,layer,&layer->state,display->layer_count)){
			primary_flags=spinlock_lock_irqsave(&layer->screen.lock);
			r=display_primary_switch_locked(display,layer,true);
			spinlock_unlock_irqrestore(&layer->screen.lock,primary_flags);
			if(r){
				layer->registered=false,display->layers=layer->next;
				display->layer_count--;
			}
			else notify=layer;
		}
		if(!r)*result=layer;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
fail:
	if(r){gfx_bo_put(layer->bo);free(layer);}
	return r;
}

int display_layer_create_bo(device*dev,display_layer**result,uint32_t id,
	gfx_bo*bo,const display_layer_state*state){
	if(!bo)return EINVAL;
	return display_layer_create_owned_int(dev,result,id,bo->cpu,bo->size,
		bo->width,bo->height,bo->stride,bo->format,state,NULL,false,NULL,bo);
}

int display_layer_create_owned_with_state(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner
){
	return display_layer_create_owned_int(
		dev,result,id,buffer,buffer_length,width,height,stride,format,
		state,owner,false,NULL,NULL
	);
}

int display_layer_create_owned_primary(
	device*dev,display_layer**result,uint32_t id,
	void*fallback,size_t fallback_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state,const void*owner,
	display_layer_storage_changed_fn storage_changed
){
	return display_layer_create_owned_int(
		dev,result,id,fallback,fallback_length,width,height,stride,format,
		state,owner,true,storage_changed,NULL
	);
}

int display_layer_create_with_state(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,
	const display_layer_state*state
){
	return display_layer_create_owned_with_state(
		dev,result,id,buffer,buffer_length,width,height,stride,format,
		state,NULL
	);
}

int display_layer_create(
	device*dev,display_layer**result,uint32_t id,
	void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format
){
	display_layer_state state={.opacity=255,.visible=true};
	return display_layer_create_with_state(
		dev,result,id,buffer,buffer_length,width,height,stride,format,&state
	);
}

int display_layer_destroy_owned(display_layer*layer,const void*owner){
	int r=0;
	area full;
	uintn_t flags,layer_flags,screen_flags,primary_flags=0;
	display_layer**entry;
	display_device*display;
	display_layer*primary=NULL,*notify=NULL;
	/* Client removal must still be able to destroy layers after unregistering. */
	if(unlikely(!layer||!layer->registered||!layer->display||
		!layer->display->registered||layer->display->dev!=layer->screen.owner))
		RET(ENODEV);
	display=layer->display;
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||display->composing||layer->screen.changing||layer->screen.flushing))r=EBUSY;
	else{
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		r=display_damage_layer_locked(display,layer,&full);
		if(!r){
			for(entry=&display->layers;*entry&&*entry!=layer;entry=&(*entry)->next);
			if(unlikely(!*entry))r=ENOENT;
			else{
				primary=display_primary_locked(display);
				if(primary&&primary!=layer&&display->layer_count==2&&display_primary_eligible_locked(display,primary,&primary->state,1)){
					primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
					r=display_primary_switch_locked(display,primary,true);
					spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
					if(!r)notify=primary;
				}
				if(r)goto out;
				*entry=layer->next,display->layer_count--;
				layer->registered=false,layer->next=NULL;
			}
		}
	}
	out:
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
	if(!r){
		display_layer_put(layer);
		/* Removal invalidates old pixels; wait briefly for a concurrent compose. */
		(void)display_layer_flush_output(display);
	}
	return r;
}

int display_layer_destroy(display_layer*layer){
	return display_layer_destroy_owned(layer,NULL);
}

size_t display_layer_count(device*dev){
	size_t count=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))return 0;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(display->registered)count=display->layer_count;
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return count;
}

screen*display_layer_get_owned_screen(display_layer*layer,const void*owner){
	display_device*display;
	screen*result=NULL;
	uintn_t flags;
	if(unlikely(!layer||!(display=layer->display)))return NULL;
	flags=spinlock_lock_irqsave(&display->layer_lock);
	if(layer->registered&&display->registered&&!display->unregistering&&
		display->dev==layer->screen.owner&&display_layer_owner_matches(layer,owner)){
		atomic_inc(&layer->references);
		atomic_inc(&display->screen_references);
		result=&layer->screen;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,flags);
	return result;
}

screen*display_layer_get_screen(display_layer*layer){
	return display_layer_get_owned_screen(layer,NULL);
}

int display_layer_get_info(display_layer*layer,display_layer_info*info){
	int r=0;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	if(unlikely(!info||!display_layer_valid(layer)))RET(EINVAL);
	display=layer->display;
	/* Keep the same display -> layer -> screen order as mutating paths. */
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered||!screen_check_locked(&layer->screen)))r=ENODEV;
	else *info=(display_layer_info){
		.id=layer->id,
		.state=layer->state,
		.buffer_size=layer->screen.buffer_size,
		.width=layer->screen.width,
		.height=layer->screen.height,
		.stride=layer->screen.stride,
		.format=layer->screen.format,
		.geometry=layer->state.geometry,
		.generation=layer->screen.generation,
		.frame=layer->screen.frame,
	};
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_layer_set_owned_state(display_layer*layer,const display_layer_state*state,const void*owner){
	int r=0;
	area full;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	display_layer_state old_state;
	display_layer_state next;
	uint64_t old_generation;
	bool notify=false,switched=false,want_direct;
	if(unlikely(!state||!display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	if(unlikely(state->z==INT32_MIN&&!owner))RET(EPERM);
	display=layer->display;
	next=*state;
	if((r=display_layer_geometry_normalize(&next.geometry,
		layer->screen.width,layer->screen.height))!=0)return r;
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||layer->screen.changing||
		(layer->screen.flushing&&!display->composing)||
		(display->composing&&(layer->primary||layer->state.overlay||next.overlay))))r=EBUSY;
	else if((r=display_layer_check_allocation(display,layer,state,layer->screen.width,layer->screen.height,false,owner))!=0){}
	else if(!display_layer_state_equal(&layer->state,&next)){
		/* only display_layer_set_solid() changes it: the caller's copy may be older than that */
		next.solid=layer->state.solid,next.solid_argb=layer->state.solid_argb;
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		r=display_damage_layer_locked(display,layer,&full);
		if(!r){
			want_direct=display_primary_eligible_locked(display,layer,&next,display->layer_count);
			if(layer->primary&&layer->direct!=want_direct){
				r=display_primary_switch_locked(display,layer,want_direct);
				if(!r)notify=true,switched=true;
			}
			if(!r){
				old_state=layer->state,old_generation=layer->screen.generation;
				layer->state=next,layer->screen.generation++;
				r=display_damage_layer_locked(display,layer,&full);
				if(r){
					layer->state=old_state,layer->screen.generation=old_generation;
					if(switched&&!display_primary_switch_locked(display,layer,!want_direct))
						notify=false;
				}
			}
		}
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	if(notify&&layer->storage_changed)
		layer->storage_changed(layer,layer->owner);
	return r;
}

int display_layer_set_state(display_layer*layer,const display_layer_state*state){
	return display_layer_set_owned_state(layer,state,NULL);
}

int display_layer_set_solid(display_layer*layer,uint64_t generation,const uint32_t*argb){
	int r=0;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	if(unlikely(!display_layer_valid(layer)))RET(EINVAL);
	display=layer->display;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(generation>layer->screen.generation)r=EINVAL;
	else if(generation<layer->surface_generation)r=ESTALE;
	/* The picture stays the same: nothing is damaged. */
	else layer->state.solid=argb!=NULL,layer->state.solid_argb=argb?*argb:0;
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

void display_layer_end_solid(display_layer*layer){
	uintn_t flags;
	if(unlikely(!display_layer_valid(layer)))return;
	flags=spinlock_lock_irqsave(&layer->display->layer_lock);
	layer->state.solid=false;
	spinlock_unlock_irqrestore(&layer->display->layer_lock,flags);
}

static int display_layer_set_owned_position_int(
	display_layer*layer,int64_t x,int64_t y,const void*owner,bool overlay_operation
){
	int r=0;
	area full,old_mapped,new_mapped;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	display_layer_state state;
	display_layer_state old_state;
	uint64_t old_generation;
	bool notify=false,software_overlay,switched=false,want_direct;
	if(unlikely(!display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	display=layer->display;
	if(!overlay_operation)
		(void)mutex_lock_uninterruptible(&display->overlay_lock);
	software_overlay=layer->state.overlay&&!display_hardware_layers(display);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(
		display->composing||display->screen.changing||layer->screen.changing||
		(!software_overlay&&display->screen.flushing)
	))r=EBUSY;
	else if(layer->state.x!=x||layer->state.y!=y){
		full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		if(!software_overlay&&display_layer_map_scanout(display,layer,&full,&old_mapped))
			r=screen_mark_dirty_locked(&display->screen,&old_mapped);
		if(r)goto out;
		state=layer->state;
		state.x=x;
		state.y=y;
		r=display_layer_check_allocation(display,layer,&state,layer->screen.width,layer->screen.height,false,owner);
		if(r)goto out;
		want_direct=display_primary_eligible_locked(display,layer,&state,display->layer_count);
		if(layer->primary&&layer->direct!=want_direct){
			r=display_primary_switch_locked(display,layer,want_direct);
			if(!r)notify=true,switched=true;
		}
		if(!r){
			old_state=layer->state,old_generation=layer->screen.generation;
			layer->state=state;
			layer->screen.generation++;
			if(!software_overlay&&display_layer_map_scanout(display,layer,&full,&new_mapped))
				r=screen_mark_dirty_locked(&display->screen,&new_mapped);
			if(r){
				layer->state=old_state,layer->screen.generation=old_generation;
				if(switched&&!display_primary_switch_locked(display,layer,!want_direct))
					notify=false;
			}
		}
	}
	out:
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(!overlay_operation)
		mutex_unlock(&display->overlay_lock);
	if(notify&&layer->storage_changed)
		layer->storage_changed(layer,layer->owner);
	return r;
}

int display_layer_set_owned_position(
	display_layer*layer,int64_t x,int64_t y,const void*owner
){
	return display_layer_set_owned_position_int(layer,x,y,owner,false);
}

int display_layer_set_position(display_layer*layer,int64_t x,int64_t y){
	return display_layer_set_owned_position(layer,x,y,NULL);
}

int display_layer_set_overlay_position(display_layer*layer,int64_t x,int64_t y){
	return display_layer_set_owned_position_int(layer,x,y,NULL,true);
}

static void display_visibility_merge(area*dirty,const area*mapped,bool*valid){
	if(!*valid){
		*dirty=*mapped;
		*valid=true;
		return;
	}
	dirty->s.x=MIN(dirty->s.x,mapped->s.x);
	dirty->s.y=MIN(dirty->s.y,mapped->s.y);
	dirty->d.x=MAX(dirty->d.x,mapped->d.x);
	dirty->d.y=MAX(dirty->d.y,mapped->d.y);
}

int display_layers_set_owned_visibility(const display_layer_visibility*updates,size_t count,const void*owner){
	int r=0;
	area dirty,mapped;
	bool dirty_valid=false;
	uintn_t output_flags,layer_flags,screen_flags;
	display_layer*first;
	display_device*display;
	if(!count)RET(0);
	if(unlikely(!updates||!(first=display_layer_valid(updates[0].layer))))RET(EINVAL);
	display=first->display;
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	output_flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||display->composing))r=EBUSY;
	for(size_t i=0;!r&&i<count;i++){
		display_layer*layer=updates[i].layer;
		if(unlikely(!layer||layer->display!=display||!layer->registered)){
			r=ENODEV;
			break;
		}
		if(unlikely(!display_layer_owner_matches(layer,owner)))r=EPERM;
		else if(unlikely(layer->primary))r=ENOTSUP;
		else{
			screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
			if(unlikely(!screen_check_locked(&layer->screen)||layer->screen.changing))r=EBUSY;
			spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
		}
	}
	for(size_t i=0;!r&&i<count;i++){
		display_layer*layer=updates[i].layer;
		area full={{0,0},{layer->screen.width,layer->screen.height}};
		if(layer->state.visible==updates[i].visible)continue;
		if(display_layer_map_scanout(display,layer,&full,&mapped))
			display_visibility_merge(&dirty,&mapped,&dirty_valid);
	}
	if(!r&&dirty_valid)r=screen_mark_dirty_locked(&display->screen,&dirty);
	for(size_t i=0;!r&&i<count;i++){
		display_layer*layer=updates[i].layer;
		if(layer->state.visible==updates[i].visible)continue;
		screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
		layer->state.visible=updates[i].visible;
		layer->screen.generation++;
		spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,output_flags);
	mutex_unlock(&display->overlay_lock);
	return r;
}

int display_layers_set_visibility(const display_layer_visibility*updates,size_t count){
	return display_layers_set_owned_visibility(updates,count,NULL);
}

static int display_layer_replace_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve,
	const void*owner,gfx_bo*bo
){
	int r=0;
	area old_full,new_full={{0,0},{width,height}};
	size_t bytes,copy_width,copy_height,required;
	void*old_buffer;
	size_t old_buffer_size,old_width,old_height,old_stride;
	color_format old_format;
	uintptr_t old_start,old_end,new_start,new_end;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	gfx_bo*old_bo;
	display_layer_state next_state;
	if(unlikely(!buffer||!buffer_length||(uint64_t)width>SIZE_MAX||(uint64_t)height>SIZE_MAX||!display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(!display_layer_owner_matches(layer,owner)))RET(EPERM);
	if(unlikely(layer->primary))RET(ENOTSUP);
	CHKRET(screen_required_size(width,height,stride,format,&required));
	next_state=layer->state;
	next_state.solid=false;
	next_state.geometry=(display_layer_geometry){0};
	CHKRET(display_layer_geometry_normalize(&next_state.geometry,width,height));
	if(unlikely(required>buffer_length))RET(ENOSPC);
	display=layer->display;
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||display->composing||layer->screen.changing||layer->screen.flushing))r=EBUSY;
	else{
		r=display_layer_check_allocation(display,layer,&layer->state,width,height,false,owner);
		if(r){
			spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
			spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
			spinlock_unlock_irqrestore(&display->screen.lock,flags);
			mutex_unlock(&display->overlay_lock);
			return r;
		}
		old_full=(area){{0,0},{layer->screen.width,layer->screen.height}};
		old_buffer=layer->screen.buffer,old_buffer_size=layer->screen.buffer_size;
		old_width=layer->screen.width,old_height=layer->screen.height;
		old_stride=layer->screen.stride,old_format=layer->screen.format;
		if(preserve&&old_format!=format)r=ENOTSUP;
		if(!r&&preserve){
			old_start=(uintptr_t)old_buffer,new_start=(uintptr_t)buffer;
			if(old_buffer_size>UINTN_MAX-old_start||buffer_length>UINTN_MAX-new_start)r=EOVERFLOW;
			else{
				old_end=old_start+old_buffer_size,new_end=new_start+buffer_length;
				if(old_start<new_end&&new_start<old_end)r=EINVAL;
			}
		}
		if(!r)r=display_damage_layer_locked(display,layer,&old_full);
		if(!r)screen_set_changing_locked(&display->screen,true),screen_set_changing_locked(&layer->screen,true);
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(r){
		mutex_unlock(&display->overlay_lock);
		return r;
	}
	if(preserve){
		if((r=gfx_bo_cpu_acquire(layer->bo)))goto restore;
		bytes=color_format_bytes(format);
		copy_width=MIN(old_width,width)*bytes;
		copy_height=MIN(old_height,height);
		for(size_t y=0;y<copy_height;y++)memcpy((uint8_t*)buffer+y*stride,(const uint8_t*)old_buffer+y*old_stride,copy_width);
	}
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	layer->screen.buffer=buffer,layer->screen.buffer_size=buffer_length;
	old_bo=layer->bo;
	gfx_bo_get(bo);
	layer->bo=bo;
	layer->state=next_state;
	layer->screen.width=width,layer->screen.height=height;
	layer->screen.stride=stride,layer->screen.format=format;
	layer->screen.dirty_valid=false,layer->screen.generation++;
	layer->surface_generation=layer->screen.generation;
	r=screen_mark_dirty_locked(&layer->screen,&new_full);
	if(!r)r=display_damage_layer_locked(display,layer,&new_full);
	screen_set_changing_locked(&layer->screen,false),screen_set_changing_locked(&display->screen,false);
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	gfx_bo_put(old_bo);
	display_clients_schedule(display);
	return r;
restore:
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	screen_set_changing_locked(&layer->screen,false),screen_set_changing_locked(&display->screen,false);
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	return r;
}

int display_layer_set_bo(display_layer*layer,gfx_bo*bo){
	if(!bo)return EINVAL;
	return display_layer_replace_surface(layer,bo->cpu,bo->size,
		bo->width,bo->height,bo->stride,bo->format,false,NULL,bo);
}

int display_layer_swap_bo(display_layer*layer,gfx_bo*bo,const area*dirty){
	int r=0;
	area clipped;
	uintn_t flags,layer_flags,screen_flags;
	display_device*display;
	gfx_bo*old_bo=NULL;
	if(unlikely(!bo||!bo->cpu||!bo->size||!dirty||!display_layer_valid(layer)))RET(EINVAL);
	if(unlikely(layer->primary))RET(ENOTSUP);
	display=layer->display;
	(void)mutex_lock_uninterruptible(&display->overlay_lock);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
	if(unlikely(!layer->registered))r=ENODEV;
	else if(unlikely(display->screen.changing||display->screen.flushing||
		layer->screen.changing||(layer->screen.flushing&&!display->composing)||
		(bo==layer->bo&&display->composing)))r=EBUSY;
	else if(unlikely(bo->width!=layer->screen.width||bo->height!=layer->screen.height||
		bo->stride!=layer->screen.stride||bo->format!=layer->screen.format||
		bo->size<layer->screen.height*layer->screen.stride))r=EINVAL;
	else{
		clipped=*dirty;
		area_fix(&clipped);
		clipped.d.x=MIN(clipped.d.x,layer->screen.width);
		clipped.d.y=MIN(clipped.d.y,layer->screen.height);
		if(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y)
			clipped=(area){{0,0},{layer->screen.width,layer->screen.height}};
		old_bo=layer->bo;
		gfx_bo_get(bo);
		layer->bo=bo;
		layer->screen.buffer=bo->cpu;
		layer->screen.buffer_size=bo->size;
		layer->screen.generation++;
		layer->state.solid=false,layer->surface_generation=layer->screen.generation;
		r=screen_mark_dirty_locked(&layer->screen,&clipped);
		if(!r)r=display_damage_layer_locked(display,layer,&clipped);
	}
	spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	mutex_unlock(&display->overlay_lock);
	if(old_bo)gfx_bo_put(old_bo);
	if(!r)display_clients_schedule(display);
	return r;
}

int display_layer_set_owned_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve,
	const void*owner
){
	return display_layer_replace_surface(layer,buffer,buffer_length,width,height,
		stride,format,preserve,owner,NULL);
}

int display_layer_set_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve
){
	return display_layer_set_owned_surface(
		layer,buffer,buffer_length,width,height,stride,format,preserve,NULL
	);
}

int display_layer_refresh_owned(display_layer*layer,const void*owner){
	screen*scr;
	int r;
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	if(unlikely(!(scr=display_layer_get_owned_screen(layer,owner))))RET(EPERM);
	r=screen_flush(scr);
	display_put_screen(scr);
	return r;
}

int display_layer_refresh(display_layer*layer){
	return display_layer_refresh_owned(layer,NULL);
}

int display_layer_refresh_owned_area(display_layer*layer,const area*dirty,const void*owner){
	screen*scr;
	int r;
	if(unlikely(!dirty))RET(EINVAL);
	if(unlikely(!display_layer_valid(layer)))RET(ENODEV);
	if(unlikely(!(scr=display_layer_get_owned_screen(layer,owner))))RET(EPERM);
	r=screen_refresh(scr,dirty);
	display_put_screen(scr);
	return r;
}

int display_layer_refresh_area(display_layer*layer,const area*dirty){
	return display_layer_refresh_owned_area(layer,dirty,NULL);
}
