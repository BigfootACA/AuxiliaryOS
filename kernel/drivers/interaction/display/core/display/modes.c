/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"display-core.h"
#include"endpoint-private.h"
#include"frame-private.h"

int display_mode_get(device*dev,size_t index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!mode))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else *mode=display->modes[index];
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_current(device*dev,size_t*index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||(!index&&!mode)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->current_mode>=display->mode_count))r=ENODEV;
	else{
		if(index)*index=display->current_mode;
		if(mode){
			display_frame_state frame;
			*mode=display->modes[display->current_mode];
			if(!display_frame_get(dev,&frame)&&frame.mode_id==mode->id)
				mode->refresh_millihz=frame.rate_millihz;
		}
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_set(device*dev,size_t index){
	int r=0;
	bool switch_mode=false,detached=false;
	uint64_t mode_generation=0;
	area full;
	size_t required;
	uintn_t flags,layer_flags;
	const display_mode*mode;
	const display_driver*driver;
	display_safe_area next_safe_area;
	display_layer*primary=NULL,*notify=NULL;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))RET(EINVAL);
	driver=(const display_driver*)dev->driver;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else if(display->endpoint&&__atomic_load_n(&display->endpoint->handoff_reserved,__ATOMIC_ACQUIRE))r=EBUSY;
	else if(index==display->current_mode)r=0;
	else if(unlikely(display->screen.changing||display->screen.flushing||display->composing))r=EBUSY;
	else if(unlikely(!driver->ops||!driver->ops->set_mode))r=ENOTSUP;
	else{
		mode=&display->modes[index];
		next_safe_area=display->safe_area;
		if((mode->width!=display->screen.width||mode->height!=display->screen.height)&&
			!display_safe_area_empty(&next_safe_area))
			display_safe_area_invalidate(&next_safe_area);
		else if(mode->width>UINT32_MAX||mode->height>UINT32_MAX||
			display_safe_area_validate(&next_safe_area,(uint32_t)mode->width,
				(uint32_t)mode->height)!=0)
			display_safe_area_invalidate(&next_safe_area);
		r=display_mode_required_size(mode,&required);
		if(!r&&required>display->screen.buffer_size)r=ENOSPC;
		if(!r){
			screen_set_changing_locked(&display->screen,true);
			primary=display_primary_locked(display);
			if(primary&&primary->direct){
				uintn_t primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
				r=display_primary_switch_locked(display,primary,false);
				spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
				if(!r)detached=true;
			}
			if(!r)switch_mode=true;
			else screen_set_changing_locked(&display->screen,false);
		}
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(!switch_mode)return r;
	r=display_fenced_invalidate(display);
	if(r){
		flags=spinlock_lock_irqsave(&display->screen.lock);
		screen_set_changing_locked(&display->screen,false);
		spinlock_unlock_irqrestore(&display->screen.lock,flags);
		return r;
	}
	r=driver->ops->set_mode(dev,mode);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(r){
		if(detached){
			uintn_t primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
			if(display_primary_switch_locked(display,primary,true)!=0)notify=primary;
			spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
		}
	}else{
		display->screen.width=mode->width,display->screen.height=mode->height;
		display->screen.stride=mode->stride,display->screen.format=mode->format;
		display->safe_area=next_safe_area;
		display_geometry_publish(display);
		display->current_mode=index,display->screen.generation++;
		mode_generation=display->screen.generation;
		display->screen.dirty_valid=false;
		if(detached&&display_primary_eligible_locked(
			display,primary,&primary->state,display->layer_count
		)){
			uintn_t primary_flags=spinlock_lock_irqsave(&primary->screen.lock);
			if(display_primary_switch_locked(display,primary,true)!=0)notify=primary;
			spinlock_unlock_irqrestore(&primary->screen.lock,primary_flags);
		}else if(detached)notify=primary;
		full=(area){{0,0},{mode->width,mode->height}};
		r=screen_mark_dirty_locked(&display->screen,&full);
	}
	if(r&&!detached){
		/* A failed mode transaction has not detached the primary storage. */
		primary=NULL;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	screen_set_changing_locked(&display->screen,false);
	if(mode_generation)display_frame_mode_changed(display);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(notify&&notify->storage_changed)
		notify->storage_changed(notify,notify->owner);
	if(mode_generation){
		display_endpoint_mode_changed(display,index,mode_generation);
		display_notify(display->dev,DISPLAY_NOTIFY_MODE_CHANGED);
		/* A new mode is a new logical size: sessions lay the output out again. */
		display_notify(display->dev,DISPLAY_NOTIFY_GEOMETRY_CHANGED);
	}
	display_clients_schedule(display);
	return r;
}

static int display_refresh_output(device*dev,bool nonblocking){
	int r=0;
	area mapped;
	bool first_frame=false;
	uintn_t flags,layer_flags,screen_flags;
	display_layer*layer;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))RET(ENODEV);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	layer_flags=spinlock_lock_irqsave(&display->layer_lock);
	if(unlikely(display->screen.changing||display->screen.flushing||display->composing))r=EBUSY;
	else for(layer=display->layers;layer;layer=layer->next){
		screen_flags=spinlock_lock_irqsave(&layer->screen.lock);
		if(unlikely(!screen_check_locked(&layer->screen)))r=EINVAL;
	else if(layer->screen.dirty_valid&&!layer->screen.flushing&&layer->state.visible){
		if(display_layer_map_scanout(display,layer,&layer->screen.dirty,&mapped))
				r=screen_mark_dirty_locked(&display->screen,&mapped);
		else{
			layer->screen.dirty_valid=false;
			if(!layer->screen.frame++)first_frame=true;
		}
		}
		spinlock_unlock_irqrestore(&layer->screen.lock,screen_flags);
		if(r)break;
	}
	spinlock_unlock_irqrestore(&display->layer_lock,layer_flags);
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(first_frame)display_notify(dev,DISPLAY_NOTIFY_FIRST_FRAME);
	if(r)return r;
	return nonblocking?screen_try_flush(&display->screen):screen_flush(&display->screen);
}

int display_refresh(device*dev){return display_refresh_output(dev,false);}
int display_try_refresh(device*dev){return display_refresh_output(dev,true);}

bool display_flush_is_nonblocking(device*dev){
	display_device*display=display_from_device(dev);
	uintn_t flags;
	bool value;

	if(!display)return false;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	value=display->screen.flushing&&display->screen.flush_nonblocking;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return value;
}

/*
 * While held, composition takes no overlay: a cursor shown before the
 * splash is done stays off its picture. Released, the overlays come back
 * with the next present.
 */
int display_hold_overlays(device *dev, bool held)
{
	display_device *display = display_from_device(dev);
	uintn_t flags;

	if (unlikely(!display))
		RET(ENODEV);
	flags = spinlock_lock_irqsave(&display->layer_lock);
	display->overlays_held = held;
	spinlock_unlock_irqrestore(&display->layer_lock, flags);
	return 0;
}

int display_refresh_area(device*dev,const area*dirty){
	screen*scr=display_get_screen(dev);
	int r;
	if(unlikely(!scr||!dirty)){
		display_put_screen(scr);
		RET(EINVAL);
	}
	r=screen_refresh(scr,dirty);
	display_put_screen(scr);
	return r;
}
