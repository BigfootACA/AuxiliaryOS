/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel window scene built on display layers.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"seat-private.h"
#include"window-private.h"

static spinlock window_registry_lock=spinlock_initiator;
static window_compositor*window_registry;

static bool window_compositor_valid(window_compositor*compositor){
	return compositor&&compositor->registered&&compositor->display&&
		compositor->active_desktop&&display_get_screen(compositor->display);
}

bool window_valid_locked(window*win,window_compositor*compositor){
	return win&&win->registered&&win->compositor==compositor&&win->layer&&
		window_desktop_valid_locked(win->desktop,compositor);
}

int window_begin_update(window*win,window_compositor**result){
	int r=0;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!window_valid_locked(win,compositor)))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		compositor->updating=true;
		*result=compositor;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static void window_finish_update(window_compositor*compositor,bool scene_changed){
	window_seat_batch batch={0};
	uintn_t flags;
	if(unlikely(!compositor))return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(scene_changed&&compositor->seat){
		batch.seat=compositor->seat;
		(void)window_seat_refresh_locked(compositor->seat,&batch);
		window_seat_batch_arm_locked(compositor->seat,&batch);
	}
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(batch.seat)window_seat_dispatch(batch.seat,&batch);
}

void window_end_update(window_compositor*compositor){
	window_finish_update(compositor,false);
}

void window_end_scene_update(window_compositor*compositor){
	window_finish_update(compositor,true);
}

static bool window_id_exists_locked(window_compositor*compositor,uint32_t id){
	for(window*win=compositor->windows;win;win=win->next)
		if(win->registered&&win->id==id)return true;
	return false;
}

static int window_allocate_id_locked(
	window_compositor*compositor,uint32_t requested,uint32_t*id
){
	if(requested!=WINDOW_ID_AUTO){
		if(window_id_exists_locked(compositor,requested))RET(EEXIST);
		*id=requested;
		RET(0);
	}
	for(size_t i=0;i<=compositor->count;i++){
		uint32_t candidate=compositor->next_id++;
		if(candidate==WINDOW_ID_AUTO)candidate=compositor->next_id++;
		if(!window_id_exists_locked(compositor,candidate)){
			*id=candidate;
			RET(0);
		}
	}
	RET(ENOSPC);
}

int window_info_from_layer(
	window*win,const display_layer_info*layer,window_info*info
){
	uintn_t flags;
	if(unlikely(!win||!layer||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&win->content.lock);
	*info=(window_info){
		.config={
			.id=win->id,
			.x=layer->state.x,
			.y=layer->state.y,
			.width=win->content.width,
			.height=win->content.height,
			.border_width=win->border_width,
			.format=win->content.format,
			.border_color=win->border_color,
			.opacity=layer->state.opacity,
			.visible=win->visible,
		},
		.z=layer->state.z,
		.stride=win->content.stride,
		.buffer_size=win->content.buffer_size,
		.frame_width=layer->width,
		.frame_height=layer->height,
		.generation=layer->generation,
		.frame=layer->frame,
	};
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	RET(0);
}

int window_compositor_create(device*display,window_compositor**result){
	int r=0;
	uintn_t flags;
	window_compositor*current;
	window_compositor*compositor;
	window_desktop*desktop;
	if(result)*result=NULL;
	if(unlikely(!display||!result||!display_get_screen(display)))RET(ENODEV);
	if(unlikely(!(compositor=zalloc(sizeof(*compositor)))))RET(ENOMEM);
	if(unlikely(!(desktop=zalloc(sizeof(*desktop))))){
		free(compositor);
		RET(ENOMEM);
	}
	spinlock_init(&compositor->lock);
	compositor->display=display;
	compositor->next_id=1;
	compositor->next_desktop_id=1;
	compositor->next_top_z=0;
	compositor->next_bottom_z=-1;
	desktop->compositor=compositor;
	atomic_set(&desktop->references,1);
	desktop->id=WINDOW_DESKTOP_ID_DEFAULT;
	desktop->generation=1;
	desktop->registered=true;
	compositor->desktops=desktop;
	compositor->active_desktop=desktop;
	compositor->desktop_count=1;
	flags=spinlock_lock_irqsave(&window_registry_lock);
	for(current=window_registry;current;current=current->registry_next){
		if(current->registered&&current->display==display){
			r=EEXIST;
			break;
		}
	}
	if(!r){
		compositor->registry_next=window_registry;
		window_registry=compositor;
		compositor->registered=true;
		*result=compositor;
	}
	spinlock_unlock_irqrestore(&window_registry_lock,flags);
	if(r){
		free(desktop);
		free(compositor);
	}
	return r;
}

int window_compositor_destroy(window_compositor*compositor){
	int r=0;
	size_t desktop_count=0;
	uintn_t flags;
	window_compositor**entry;
	window_desktop*desktops=NULL;
	bool default_found=false;
	bool torn_down=false;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->count||compositor->seat||compositor->updating||compositor->committing))r=EBUSY;
	else{
		desktops=compositor->desktops;
		if(unlikely(!desktops||!window_desktop_valid_locked(compositor->active_desktop,compositor)))r=EFAULT;
		else for(window_desktop*desktop=desktops;desktop;desktop=desktop->next){
			if(unlikely(!window_desktop_valid_locked(desktop,compositor)||desktop->window_count||atomic_read(&desktop->references)!=1)){
				r=EBUSY;
				break;
			}
			if(desktop->id==WINDOW_DESKTOP_ID_DEFAULT)default_found=true;
			desktop_count++;
		}
		if(!r&&unlikely(!default_found||desktop_count!=compositor->desktop_count))r=EFAULT;
		if(!r){
			for(window_desktop*desktop=desktops;desktop;desktop=desktop->next){
				desktop->registered=false;
				desktop->compositor=NULL;
			}
			compositor->desktops=NULL;
			compositor->active_desktop=NULL;
			compositor->desktop_count=0;
			compositor->registered=false;
			torn_down=true;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	flags=spinlock_lock_irqsave(&window_registry_lock);
	for(
		entry=&window_registry;*entry&&*entry!=compositor;
		entry=&(*entry)->registry_next
	);
	if(*entry)*entry=compositor->registry_next;
	else r=ENOENT;
	spinlock_unlock_irqrestore(&window_registry_lock,flags);
	if(torn_down){
		while(desktops){
			window_desktop*next=desktops->next;
			desktops->next=NULL;
			window_desktop_put(desktops);
			desktops=next;
		}
		free(compositor);
	}
	return r;
}

size_t window_compositor_count(window_compositor*compositor){
	size_t count=0;
	uintn_t flags;
	if(unlikely(!compositor))return 0;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->registered)count=compositor->count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return count;
}

static int window_create_internal(
	window_compositor*compositor,window_desktop*requested,
	const window_config*config,window**result
){
	int r=0;
	uint32_t id=0;
	uint64_t sequence=0;
	int32_t z=0;
	uintn_t flags;
	window*win;
	window_desktop*desktop;
	display_layer_state state;
	bool active;
	bool invalid;
	if(result)*result=NULL;
	invalid=!config||!result||!window_compositor_valid(compositor);
	if(!invalid)invalid=!config->width||!config->height||config->width>INT64_MAX||config->height>INT64_MAX;
	if(unlikely(invalid))RET(EINVAL);
	if(unlikely(!(win=zalloc(sizeof(*win)))))RET(ENOMEM);
	win->compositor=compositor;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else if(unlikely(!window_desktop_valid_locked(requested?:compositor->active_desktop,compositor)))r=ENODEV;
	else if(unlikely(compositor->next_top_z>INT32_MAX))r=EOVERFLOW;
	else r=window_allocate_id_locked(compositor,config->id,&id);
	if(!r){
		desktop=requested?:compositor->active_desktop;
		active=desktop==compositor->active_desktop;
		z=(int32_t)compositor->next_top_z++;
		sequence=compositor->next_sequence++;
		compositor->updating=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)goto fail;
	state=(display_layer_state){
		.x=config->x,
		.y=config->y,
		.z=z,
		.opacity=config->opacity,
		.visible=config->visible&&active,
	};
	r=window_surface_create(win,config,&state);
	if(r){
		window_end_update(compositor);
		goto fail;
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	win->id=id;
	win->desktop=desktop;
	win->sequence=sequence;
	win->visible=config->visible;
	win->registered=true;
	win->next=compositor->windows;
	compositor->windows=win;
	compositor->count++;
	desktop->window_count++;
	desktop->generation++;
	compositor->updating=false;
	*result=win;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	RET(0);
fail:
	free(win);
	return r;
}

int window_create(
	window_compositor*compositor,const window_config*config,window**result
){
	return window_create_internal(compositor,NULL,config,result);
}

int window_create_on_desktop(
	window_desktop*desktop,const window_config*config,window**result
){
	return window_create_internal(desktop?desktop->compositor:NULL,desktop,config,result);
}

int window_destroy(window*win){
	int r;
	uintn_t flags;
	window**entry;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(entry=&compositor->windows;*entry&&*entry!=win;entry=&(*entry)->next);
	if(unlikely(!*entry)){
		compositor->updating=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		RET(EFAULT);
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	r=window_surface_destroy(win);
	if(r){
		window_end_update(compositor);
		return r;
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(likely(*entry==win)){
		*entry=win->next;
		compositor->count--;
		win->desktop->window_count--;
		win->desktop->generation++;
	}else WARN_ON(true);
	win->registered=false;
	win->next=NULL;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_end_scene_update(compositor);
	free(win);
	return 0;
}

window_desktop*window_get_desktop(window*win){
	window_desktop*desktop=NULL;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor))return NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_valid_locked(win,compositor))desktop=win->desktop;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return desktop;
}

int window_get_info(window*win,window_info*info){
	int r;
	uintn_t flags;
	display_layer_info layer;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!window_valid_locked(win,compositor)))r=ENODEV;
	else if(unlikely(compositor->updating))r=EBUSY;
	else if((r=display_layer_get_info(win->layer,&layer))==0)
		r=window_info_from_layer(win,&layer,info);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static int window_read_layer_state(window*win,display_layer_state*state){
	int r;
	display_layer_info info;
	if(unlikely(!state))RET(EINVAL);
	if((r=display_layer_get_info(win->layer,&info))!=0)return r;
	*state=info.state;
	RET(0);
}

int window_move(window*win,int64_t x,int64_t y){
	int r;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r){
		state.x=x;
		state.y=y;
		r=display_layer_set_state(win->layer,&state);
	}
	if(r)window_end_update(compositor);
	else window_end_scene_update(compositor);
	return r;
}

int window_set_visible(window*win,bool visible){
	int r;
	uintn_t flags;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r){
		state.visible=visible&&win->desktop==compositor->active_desktop;
		r=display_layer_set_state(win->layer,&state);
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(!r&&win->visible!=visible){
		win->visible=visible;
		win->desktop->generation++;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)window_end_update(compositor);
	else window_end_scene_update(compositor);
	return r;
}

int window_set_opacity(window*win,uint8_t opacity){
	int r;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r){
		state.opacity=opacity;
		r=display_layer_set_state(win->layer,&state);
	}
	if(r)window_end_update(compositor);
	else window_end_scene_update(compositor);
	return r;
}

static int window_restack(window*win,bool raise){
	int r=0;
	int64_t z;
	uintn_t flags;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	flags=spinlock_lock_irqsave(&compositor->lock);
	z=raise?compositor->next_top_z:compositor->next_bottom_z;
	if(z>INT32_MAX||z<INT32_MIN)r=EOVERFLOW;
	else if(raise)compositor->next_top_z++;
	else compositor->next_bottom_z--;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r)r=window_read_layer_state(win,&state);
	if(!r){
		state.z=(int32_t)z;
		r=display_layer_set_state(win->layer,&state);
	}
	if(r)window_end_update(compositor);
	else window_end_scene_update(compositor);
	return r;
}

int window_raise(window*win){
	return window_restack(win,true);
}

int window_lower(window*win){
	return window_restack(win,false);
}
