/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Virtual desktop lifetime and atomic activation.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/display.h>
#include<kernel/task/task.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"window-private.h"
#include"seat-private.h"

bool window_desktop_valid_locked(window_desktop*desktop,window_compositor*compositor){
	return desktop&&desktop->registered&&desktop->compositor==compositor;
}

window_desktop*window_desktop_get_locked(window_desktop*desktop,window_compositor*compositor){
	if(!window_desktop_valid_locked(desktop,compositor))return NULL;
	atomic_inc(&desktop->references);
	return desktop;
}

void window_desktop_put(window_desktop*desktop){
	if(desktop&&atomic_dec_and_test(&desktop->references))free(desktop);
}

static bool window_desktop_id_exists_locked(window_compositor*compositor,uint32_t id){
	for(window_desktop*desktop=compositor->desktops;desktop;desktop=desktop->next)
		if(desktop->registered&&desktop->id==id)return true;
	return false;
}

static int window_desktop_allocate_id_locked(window_compositor*compositor,uint32_t requested,uint32_t*assigned){
	if(requested!=WINDOW_DESKTOP_ID_AUTO){
		if(window_desktop_id_exists_locked(compositor,requested))RET(EEXIST);
		*assigned=requested;
		RET(0);
	}
	if(unlikely(compositor->desktop_count>=UINT32_MAX))RET(ENOSPC);
	for(size_t attempt=0;attempt<=compositor->desktop_count;attempt++){
		uint32_t candidate=compositor->next_desktop_id++;
		if(candidate==WINDOW_DESKTOP_ID_AUTO)candidate=compositor->next_desktop_id++;
		if(!window_desktop_id_exists_locked(compositor,candidate)){
			*assigned=candidate;
			RET(0);
		}
	}
	RET(ENOSPC);
}

size_t window_compositor_desktop_count(window_compositor*compositor){
	size_t count=0;
	uintn_t flags;
	if(unlikely(!compositor))return 0;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->registered)count=compositor->desktop_count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return count;
}

int window_compositor_active_desktop(window_compositor*compositor,window_desktop**result){
	int r=0;
	uintn_t flags;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!window_desktop_valid_locked(compositor->active_desktop,compositor)))r=ENODEV;
	else *result=window_desktop_get_locked(compositor->active_desktop,compositor);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_compositor_find_desktop(
	window_compositor*compositor,uint32_t id,window_desktop**result
){
	int r=ENOENT;
	uintn_t flags;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else for(window_desktop*desktop=compositor->desktops;desktop;desktop=desktop->next)
		if(window_desktop_valid_locked(desktop,compositor)&&desktop->id==id){
			*result=window_desktop_get_locked(desktop,compositor);
			r=0;
			break;
		}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_compositor_find_desktop_index(
	window_compositor*compositor,uint32_t index,window_desktop**result
){
	int r=ENOENT;
	uintn_t flags;
	window_desktop*desktop;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else{
		desktop=compositor->desktops;
		while(desktop&&index)desktop=desktop->next,index--;
		if(window_desktop_valid_locked(desktop,compositor)){
			*result=window_desktop_get_locked(desktop,compositor);
			r=0;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_desktop_create(window_compositor*compositor,uint32_t id,window_desktop**result){
	int r=0;
	uintn_t flags;
	uint32_t assigned=0;
	window_desktop*desktop;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	if(unlikely(!(desktop=zalloc(sizeof(*desktop)))))RET(ENOMEM);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else if(unlikely(compositor->desktop_count==SIZE_MAX))r=EOVERFLOW;
	else r=window_desktop_allocate_id_locked(compositor,id,&assigned);
	if(!r){
		desktop->compositor=compositor;
		atomic_set(&desktop->references,2);
		desktop->id=assigned;
		desktop->generation=1;
		desktop->registered=true;
		desktop->next=compositor->desktops;
		compositor->desktops=desktop;
		compositor->desktop_count++;
		*result=desktop;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)free(desktop);
	return r;
}

int window_desktop_destroy(window_desktop*desktop){
	int r=0;
	uintn_t flags;
	window_desktop**entry;
	window_compositor*compositor;
	if(unlikely(!desktop))RET(EINVAL);
	if(unlikely(!(compositor=desktop->compositor)))RET(ENODEV);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_desktop_valid_locked(desktop,compositor)))r=ENODEV;
	else if(unlikely(
		desktop->id==WINDOW_DESKTOP_ID_DEFAULT||desktop==compositor->active_desktop||
		desktop->window_count||atomic_read(&desktop->references)!=2
	))r=EBUSY;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		for(entry=&compositor->desktops;*entry&&*entry!=desktop;entry=&(*entry)->next);
		if(unlikely(!*entry))r=ENOENT;
		else{
			*entry=desktop->next;
			compositor->desktop_count--;
			desktop->registered=false;
			desktop->compositor=NULL;
			desktop->next=NULL;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r){
		window_desktop_put(desktop);
		window_desktop_put(desktop);
	}
	return r;
}

int window_desktop_get_info(window_desktop*desktop,window_desktop_info*info){
	int r=0;
	uintn_t flags;
	window_compositor*compositor;
	if(unlikely(!desktop||!info))RET(EINVAL);
	if(unlikely(!(compositor=desktop->compositor)))RET(ENODEV);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_desktop_valid_locked(desktop,compositor)))r=ENODEV;
	else *info=(window_desktop_info){
		.id=desktop->id,
		.window_count=desktop->window_count,
		.generation=desktop->generation,
		.active=desktop==compositor->active_desktop,
	};
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static void window_desktop_end_update(window_compositor*compositor){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

static int window_desktop_refresh(window_compositor*compositor){
	unsigned retries=0;
	int r;
	do{
		r=display_refresh(compositor->display);
		if(r!=EBUSY||!sched_is_enabled()||retries>=40U)break;
		task_msleep(1);
		retries++;
	}while(r==EBUSY);
	return r;
}

int window_desktop_activate(window_desktop*desktop){
	int r=0;
	size_t count=0,current=0;
	uintn_t flags;
	window_desktop*old;
	window_compositor*compositor;
	display_layer_visibility*updates=NULL;
	window_seat_batch batch={0};
	bool activated=false;
	if(unlikely(!desktop))RET(EINVAL);
	if(unlikely(!(compositor=desktop->compositor)))RET(ENODEV);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_desktop_valid_locked(desktop,compositor)))r=ENODEV;
	else if(compositor->modal&&desktop!=compositor->active_desktop)r=EBUSY;
	else if(desktop==compositor->active_desktop){
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		return window_desktop_refresh(compositor);
	}else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		old=compositor->active_desktop;
		if(unlikely(!window_desktop_valid_locked(old,compositor)))r=EFAULT;
		else if(unlikely(old->window_count>SIZE_MAX-desktop->window_count))r=EOVERFLOW;
		else{
			count=old->window_count+desktop->window_count;
			compositor->updating=true;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	if(count>SIZE_MAX/sizeof(*updates))r=EOVERFLOW;
	else if(count&&unlikely(!(updates=zalloc(count*sizeof(*updates)))))r=ENOMEM;
	if(r){
		window_desktop_end_update(compositor);
		return r;
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_desktop_valid_locked(desktop,compositor)||compositor->active_desktop!=old||!compositor->updating))r=EFAULT;
	else for(window*win=compositor->windows;win;win=win->next)
		if(win->registered&&(win->desktop==old||win->desktop==desktop)){
			if(unlikely(current>=count)){
				r=EFAULT;
				break;
			}
			updates[current++]=(display_layer_visibility){
				.layer=win->layer,
				.visible=win->desktop==desktop&&win->visible&&!win->content_pending,
			};
		}
	if(!r&&unlikely(current!=count))r=EFAULT;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r)r=display_layers_set_visibility(updates,count);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(!r){
		compositor->active_desktop=desktop;
		old->generation++;
		desktop->generation++;
		activated=true;
		if(compositor->seat){
			int seat_result;
			batch.seat=compositor->seat;
			seat_result=window_seat_refresh_locked(compositor->seat,&batch);
			if(seat_result)r=seat_result;
			window_seat_batch_arm_locked(compositor->seat,&batch);
		}
	}
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(batch.seat)window_seat_dispatch(batch.seat,&batch);
	free(updates);
	if(activated){
		int refresh=window_desktop_refresh(compositor);
		if(!r)r=refresh;
	}
	return r;
}

int window_set_desktop(window*win,window_desktop*desktop){
	int r=0;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	display_layer_visibility update;
	window_seat_batch batch={0};
	bool applied=false,change=false;
	if(unlikely(!compositor||!desktop))RET(EINVAL);
	if(unlikely(!desktop->compositor))RET(ENODEV);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!window_valid_locked(win,compositor)||!window_desktop_valid_locked(desktop,compositor)))r=ENODEV;
	else if(compositor->modal==win&&desktop!=compositor->active_desktop)r=EBUSY;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else if(win->desktop==desktop)r=0;
	else{
		compositor->updating=true;
		update=(display_layer_visibility){.layer=win->layer,
			.visible=desktop==compositor->active_desktop&&win->visible&&
				!win->content_pending};
		change=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	if(!change)return window_desktop_refresh(compositor);
	r=display_layers_set_visibility(&update,1);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(!r&&window_valid_locked(win,compositor)&&window_desktop_valid_locked(desktop,compositor)){
		window_desktop*old=win->desktop;
		if(old!=desktop){
			old->window_count--;
			old->generation++;
			desktop->window_count++;
			desktop->generation++;
			win->desktop=desktop;
			applied=true;
			if(compositor->seat){
				int seat_result;
				batch.seat=compositor->seat;
				seat_result=window_seat_refresh_locked(compositor->seat,&batch);
				if(seat_result)r=seat_result;
				window_seat_batch_arm_locked(compositor->seat,&batch);
			}
		}
	}else if(!r)r=EFAULT;
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(batch.seat)window_seat_dispatch(batch.seat,&batch);
	if(applied){
		int refresh=window_desktop_refresh(compositor);
		if(!r)r=refresh;
	}
	return r;
}
