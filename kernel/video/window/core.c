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
#define TAG "window"
#include<kernel/core/log.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"seat-private.h"
#include"window-private.h"

#define WINDOW_TRANSACTION_RETRY_LIMIT 250U
#define WINDOW_FLUSH_WAIT_MS 2000U

static spinlock window_registry_lock=spinlock_initiator;
static window_compositor*window_registry;

static void window_flush_worker(work_struct*work);
void window_present_pending(window_compositor*compositor);

static void window_replay_work(work_struct*work){
	window_compositor*compositor=container_of_work(
		to_delayed_work(work),window_compositor,replay_work.work
	);
	bool applied=window_apply_pending_layer_states(compositor);
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	bool present=applied||compositor->present_pending;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(present)window_present_pending(compositor);
}

int window_output_logical_info(device*display,screen_info*info){
	display_geometry_snapshot snapshot;
	int r;
	if(unlikely(!display||!info))RET(ENODEV);
	r=display_get_geometry_snapshot(display,&snapshot);
	/* A display being unregistered is no longer found, that is a gone output. */
	if(r==EINVAL&&!display_from_device(display))r=ENODEV;
	if(!r){
		*info=snapshot.scanout;
		info->width=snapshot.logical_width,info->height=snapshot.logical_height;
	}
	if(!r&&unlikely(!info->width||!info->height||info->width>(size_t)INT64_MAX||info->height>(size_t)INT64_MAX))r=ERANGE;
	return r;
}

bool window_output_pixel_allowed(device*dev,int64_t x,int64_t y){
	display_device*display=display_from_device(dev);
	area logical,scanout;
	uint64_t width,height;
	uintn_t flags;
	bool allowed=false,swap;
	if(!display||x<0||y<0||x>=INT64_MAX||y>=INT64_MAX)return false;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	swap=display->rotation==90||display->rotation==270;
	width=swap?display->screen.height:display->screen.width;
	height=swap?display->screen.width:display->screen.height;
	if((uint64_t)x<width&&(uint64_t)y<height&&
		display->screen.width<=UINT32_MAX&&display->screen.height<=UINT32_MAX){
		logical=(area){{x,y},{x+1,y+1}};
		if(display_area_to_scanout(display,&logical,&scanout))
			allowed=display_safe_area_pixel_allowed(&display->safe_area,
				(uint32_t)display->screen.width,(uint32_t)display->screen.height,
				(uint32_t)scanout.s.x,(uint32_t)scanout.s.y);
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return allowed;
}

static bool window_compositor_valid(window_compositor*compositor){
	screen*output;
	bool valid;
	if(!compositor||!compositor->registered||!compositor->display||!compositor->active_desktop)
		return false;
	output=display_get_screen(compositor->display);
	valid=output!=NULL;
	display_put_screen(output);
	return valid;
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

static void window_rollback_visible_locked(window*win,bool requested){
	if(!win||!win->registered||!win->desktop||win->visible!=requested)return;
	win->visible=!requested;
	win->desktop->generation++;
}

static void window_restore_visible_locked(window*win,bool visible){
	if(!win||!win->registered||!win->desktop||win->visible==visible)return;
	win->visible=visible;
	win->desktop->generation++;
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
	if(window_apply_pending_layer_states(compositor))window_present_pending(compositor);
	if(batch.seat)window_seat_dispatch(batch.seat,&batch);
}

bool window_apply_pending_layer_states(window_compositor*compositor){
	window_seat_batch batch={0};
	uintn_t flags;
	bool applied=false;
	bool retry=false;
	if(!compositor)return false;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->updating||compositor->committing){
		bool pending=false;
		for(window*win=compositor->windows;win;win=win->next)
			if(win->registered&&win->layer_state_pending){pending=true;break;}
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		if(pending)(void)mod_delayed_work(system_wq,&compositor->replay_work,1);
		return false;
	}
	compositor->updating=true;
	for(window*win=compositor->windows;win;win=win->next){
		for(;;){
			display_layer_info info;
			display_layer_visibility update;
			bool old_visible, old_logical, have_old_visible=false;
			uint64_t sequence;
			int r;
			if(!win->registered||!win->layer_state_pending)break;
			sequence=win->layer_state_sequence;
			old_logical=win->layer_state_old_visible;
			update=(display_layer_visibility){
				.layer=win->layer,
				.visible = win->visible && !win->content_pending &&
					   win->desktop == compositor->active_desktop,
			};
			old_visible=update.visible;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			if (display_layer_get_info(update.layer, &info) == 0){
				old_visible=info.state.visible;
				have_old_visible=true;
			}
			r=display_layers_set_visibility(&update,1);
			flags=spinlock_lock_irqsave(&compositor->lock);
			if (!win->registered)
				break;
			if (win->layer_state_sequence != sequence)
				continue;
			if(r==EBUSY){
				retry=true;
				break;
			}
			if(r){
				display_layer_visibility restore={
					.layer=win->layer,
					.visible=old_visible,
				};
				win->layer_state_pending=false;
				/* Keep a request that asked for no change on screen, as on an inactive desktop. */
				if(!have_old_visible||old_visible!=update.visible)
					window_restore_visible_locked(win,old_logical);
				log_debug("window-visible-replay: id=%u r=%d",win->id,r);
				spinlock_unlock_irqrestore(&compositor->lock,flags);
				(void)display_layers_set_visibility(&restore,1);
				flags = spinlock_lock_irqsave(&compositor->lock);
				break;
			}
			win->layer_state_pending=false;
			applied=true;
			break;
		}
	}
	for(window*win=compositor->windows;win;win=win->next)
		if(win->registered&&win->layer_state_pending){retry=true;break;}
	if(applied&&compositor->seat){
		batch.seat=compositor->seat;
		(void)window_seat_refresh_locked(compositor->seat,&batch);
		window_seat_batch_arm_locked(compositor->seat,&batch);
	}
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(retry)(void)mod_delayed_work(system_wq,&compositor->replay_work,1);
	if(batch.seat)window_seat_dispatch(batch.seat,&batch);
	return applied;
}

void window_present_pending(window_compositor*compositor){
	int r;
	uintn_t flags;
	if(!compositor)return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->updating||compositor->committing){
		compositor->present_pending=true;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		(void)mod_delayed_work(system_wq,&compositor->replay_work,1);
		return;
	}
	compositor->present_pending=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	r=display_refresh(compositor->display);
	if(r==EBUSY){
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->present_pending=true;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		/* The worker waits for the output's next event; the caller has clients to serve. */
		if(compositor->flush_wq)queue_work(compositor->flush_wq,&compositor->flush_work);
		else (void)mod_delayed_work(system_wq,&compositor->replay_work,1);
	}
}

bool window_compositor_take_first_frames(window_compositor*compositor){
	display_layer_info layer;
	uintn_t flags;
	bool taken=false;
	if(unlikely(!compositor))return false;
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(window*win=compositor->windows;win;win=win->next){
		if(!win->registered||win->first_frame_told||
			display_layer_get_info(win->layer,&layer)!=0||!layer.frame)continue;
		win->first_frame_told=true;
		taken=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return taken;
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

typedef struct window_order_entry{
	window*win;
	display_layer_state state;
	uint64_t sequence;
	uint32_t id;
}window_order_entry;

static bool window_order_before(const window_order_entry*first,const window_order_entry*second){
	if(first->state.z!=second->state.z)return first->state.z<second->state.z;
	if(first->sequence!=second->sequence)return first->sequence<second->sequence;
	return first->id<second->id;
}

static void window_order_sift(window_order_entry*entries,size_t root,size_t count){
	for(;;){
		size_t child,selected=root;
		window_order_entry entry;
		if(root>=count/2U)return;
		child=root*2U+1U;
		if(window_order_before(&entries[selected],&entries[child]))selected=child;
		if(child+1U<count&&window_order_before(&entries[selected],&entries[child+1U]))
			selected=child+1U;
		if(selected==root)return;
		entry=entries[root],entries[root]=entries[selected],entries[selected]=entry;
		root=selected;
	}
}

static void window_order_sort(window_order_entry*entries,size_t count){
	for(size_t root=count/2U;root;root--)
		window_order_sift(entries,root-1U,count);
	for(size_t remaining=count;remaining>1U;remaining--){
		window_order_entry entry=entries[0];
		entries[0]=entries[remaining-1U],entries[remaining-1U]=entry;
		window_order_sift(entries,0,remaining-1U);
	}
}

static int window_order_normalize(window_compositor*compositor){
	window_order_entry*entries=NULL;
	size_t count,current=0;
	int64_t base;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!compositor->updating))r=ENODEV;
	else count=compositor->count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	if(unlikely(count>(size_t)UINT32_MAX-1U))RET(ENOSPC);
	if(unlikely(count>SIZE_MAX/sizeof(*entries)))RET(EOVERFLOW);
	if(count&&unlikely(!(entries=zalloc(count*sizeof(*entries)))))RET(ENOMEM);
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(window*win=compositor->windows;win;win=win->next){
		if(unlikely(!win->registered||current>=count)){
			r=EFAULT;
			break;
		}
		entries[current++]=(window_order_entry){
			.win=win,
			.sequence=win->sequence,
			.id=win->id,
		};
	}
	if(!r&&unlikely(current!=count))r=EFAULT;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)goto out;
	for(size_t index=0;index<count;index++){
		display_layer_info info;
		if((r=display_layer_get_info(entries[index].win->layer,&info))!=0)goto out;
		entries[index].state=info.state;
	}
	window_order_sort(entries,count);
	base=-(int64_t)(count/2U);
	for(size_t index=0;index<count;index++){
		int32_t target=entries[index].win->system_cursor?INT32_MAX:
			entries[index].win==compositor->modal?INT32_MAX-1:(int32_t)(base+(int64_t)index);
		if(target>=entries[index].state.z)continue;
		entries[index].state.z=target;
		if((r=display_layer_set_state(entries[index].win->layer,&entries[index].state))!=0)goto out;
	}
	for(size_t index=count;index;index--){
		window_order_entry*entry=&entries[index-1U];
		int32_t target=entry->win->system_cursor?INT32_MAX:
			entry->win==compositor->modal?INT32_MAX-1:(int32_t)(base+(int64_t)(index-1U));
		if(target<=entry->state.z)continue;
		entry->state.z=target;
		if((r=display_layer_set_state(entry->win->layer,&entry->state))!=0)goto out;
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(size_t index=0;index<count;index++)entries[index].win->sequence=index;
	compositor->next_sequence=count;
	compositor->next_bottom_z=base-1;
	compositor->next_top_z=base+(int64_t)count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
out:
	free(entries);
	return r;
}

static int window_order_reserve(
	window_compositor*compositor,bool top,bool sequence_required,
	int32_t*z,uint64_t*sequence
){
	bool normalize;
	uintn_t flags;
	int r=0;
	if(unlikely(!compositor||!z||!sequence))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!compositor->updating))r=ENODEV;
	normalize=!r&&(
		compositor->next_top_z>INT32_MAX||
		compositor->next_top_z>=INT32_MAX-2||compositor->next_bottom_z<INT32_MIN||
		(sequence_required&&compositor->next_sequence==UINT64_MAX)
	);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	if(normalize&&((r=window_order_normalize(compositor))!=0))return r;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||!compositor->updating))r=ENODEV;
	else{
		int64_t candidate=top?compositor->next_top_z:compositor->next_bottom_z;
		if(unlikely(candidate>INT32_MAX||candidate<INT32_MIN))r=ENOSPC;
		else if(unlikely(sequence_required&&compositor->next_sequence==UINT64_MAX))r=ENOSPC;
		else{
			*z=(int32_t)candidate;
			*sequence=compositor->next_sequence;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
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
			.input_ignore=win->input_ignore,
			.keyboard_focus_ignore=win->keyboard_focus_ignore,
			.role=win->role,
			.secure_input=win->secure_input,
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
	if(unlikely(!display||!result))RET(ENODEV);
	{
		screen*output=display_get_screen(display);
		if(!output)RET(ENODEV);
		display_put_screen(output);
	}
	if(unlikely(!(compositor=zalloc(sizeof(*compositor)))))RET(ENOMEM);
	if(unlikely(!(desktop=zalloc(sizeof(*desktop))))){
		free(compositor);
		RET(ENOMEM);
	}
	spinlock_init(&compositor->lock);
	if(unlikely(!(compositor->flush_wq=alloc_ordered_workqueue("window-flush",0)))){
		free(desktop);
		free(compositor);
		RET(ENOMEM);
	}
	INIT_WORK(&compositor->flush_work,window_flush_worker);
	delayed_work_init(&compositor->replay_work,window_replay_work);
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
		destroy_workqueue(compositor->flush_wq);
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
	(void)cancel_delayed_work_sync(&compositor->replay_work);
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
		/* A flush waiting for the output ends at once now that the compositor is gone. */
		display_compose_event(display_from_device(compositor->display));
		/* The worker may have asked for a replay since the first cancel; it no longer can. */
		(void)cancel_delayed_work_sync(&compositor->replay_work);
		destroy_workqueue(compositor->flush_wq);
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

static int window_create_prepared(window_compositor *compositor,
				  window_desktop *requested,
				  const window_config *config,
				  window_surface_prepared *prepared,
				  window **result)
{
	int r = 0;
	uint32_t id = 0;
	uint64_t sequence = 0;
	int32_t z = 0;
	uintn_t flags;
	window *win;
	window_desktop *desktop = NULL;
	display_layer_state state;
	bool active = false;

	win = zalloc(sizeof(*win));
	if (unlikely(!win))
		RET(ENOMEM);
	win->compositor = compositor;
	flags = spinlock_lock_irqsave(&compositor->lock);
	if (unlikely(!compositor->registered))
		r = ENODEV;
	else if (unlikely(compositor->updating || compositor->committing))
		r = EBUSY;
	else if (unlikely(!window_desktop_valid_locked(
			requested ?: compositor->active_desktop, compositor)))
		r = ENODEV;
	else
		r = window_allocate_id_locked(compositor, config->id, &id);
	if (!r) {
		desktop = requested ?: compositor->active_desktop;
		active = desktop == compositor->active_desktop;
		compositor->updating = true;
	}
	spinlock_unlock_irqrestore(&compositor->lock, flags);
	if (r)
		goto fail;
	r = window_order_reserve(compositor, true, true, &z, &sequence);
	if (r) {
		window_end_update(compositor);
		goto fail;
	}
	state = (display_layer_state){
		.x = config->x,
		.y = config->y,
		.z = z,
		.opacity = config->opacity,
		.visible = config->visible && active,
		.opaque = config->opacity == 255 && !config->input_ignore,
		.overlay = false,
		.corner_radius = (uint32_t)window_surface_corner_radius(
			config->width + config->border_width * 2,
			config->height + config->border_width * 2,
			config->border_width, config->format
		),
	};
	r = window_surface_attach(win, config, &state, prepared);
	if (r) {
		window_end_update(compositor);
		goto fail;
	}
	flags = spinlock_lock_irqsave(&compositor->lock);
	win->id = id;
	win->desktop = desktop;
	win->sequence = sequence;
	win->visible = config->visible;
	win->input_ignore = config->input_ignore;
	win->keyboard_focus_ignore = config->keyboard_focus_ignore;
	win->role = config->role;
	win->secure_input = config->secure_input;
	win->registered = true;
	win->next = compositor->windows;
	compositor->windows = win;
	compositor->count++;
	compositor->next_top_z = (int64_t)z + 1;
	compositor->next_sequence = sequence + 1U;
	desktop->window_count++;
	desktop->generation++;
	*result = win;
	spinlock_unlock_irqrestore(&compositor->lock, flags);
	window_end_update(compositor);
	log_verb(
		"window-create: id=%u vis=%d ignore=%d no-kbd-focus=%d opaque=%d %zux%zu @%lld,%lld z=%d",
		id, config->visible ? 1 : 0, config->input_ignore ? 1 : 0,
		config->keyboard_focus_ignore ? 1 : 0, state.opaque ? 1 : 0,
		config->width, config->height,
		(long long)config->x, (long long)config->y, z
	);
	RET(0);
fail:
	free(win);
	return r;
}

static bool window_create_args_valid(window_compositor *compositor,
				     const window_config *config,
				     window **result)
{
	if (!config || !result || !window_compositor_valid(compositor))
		return false;
	if (!config->width || !config->height)
		return false;
#if WORD_SIZE == 8
	if (config->width > INT64_MAX || config->height > INT64_MAX)
		return false;
#endif
	return true;
}

static int window_create_internal(window_compositor *compositor,
				  window_desktop *requested,
				  const window_config *config,
				  window **result)
{
	window_surface_prepared prepared = { 0 };
	int r;

	if (result)
		*result = NULL;
	if (unlikely(!window_create_args_valid(compositor, config, result)))
		RET(EINVAL);
	/* Allocate and prepare surface storage before taking compositor->updating. */
	CHKRET(window_surface_alloc_prepared(config, &prepared));
	r = window_create_prepared(compositor, requested, config, &prepared, result);
	if (r)
		window_surface_release_prepared(&prepared);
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

int window_create_on_desktop_retry(
	window_desktop *desktop, const window_config *config,
	window **result, unsigned int retry_limit
)
{
	window_compositor *compositor = desktop ? desktop->compositor : NULL;
	window_surface_prepared prepared = { 0 };
	unsigned int retries = 0;
	int r, sleep_result;

	if (result)
		*result = NULL;
	if (unlikely(!window_create_args_valid(compositor, config, result)))
		RET(EINVAL);
	CHKRET(window_surface_alloc_prepared(config, &prepared));
	do {
		r = window_create_prepared(compositor, desktop, config, &prepared, result);
		if (r != EBUSY || !sched_is_enabled() || retries >= retry_limit)
			break;
		sleep_result = task_msleep_interruptible(1);
		if (sleep_result != 0) {
			r = sleep_result;
			break;
		}
		retries++;
	} while (r == EBUSY);
	if (r)
		window_surface_release_prepared(&prepared);
	return r;
}

int window_destroy(window *win)
{
	int r;
	uintn_t flags;
	window **entry;
	window_compositor *compositor;
	void *old_buffer = NULL;
	gfx_bo *old_bo = NULL;

	r = window_begin_update(win, &compositor);
	if (r)
		return r;
	flags = spinlock_lock_irqsave(&compositor->lock);
	for (entry = &compositor->windows; *entry && *entry != win; entry = &(*entry)->next)
		;
	if (unlikely(!*entry)) {
		spinlock_unlock_irqrestore(&compositor->lock, flags);
		window_end_update(compositor);
		RET(EFAULT);
	}
	spinlock_unlock_irqrestore(&compositor->lock, flags);
	r = window_surface_destroy_detach(win, &old_buffer, &old_bo);
	if (r) {
		window_end_update(compositor);
		return r;
	}
	if(compositor->seat)
		(void)window_seat_cancel_stylus(compositor->seat,win);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(likely(*entry==win)){
		*entry=win->next;
		compositor->count--;
		win->desktop->window_count--;
		win->desktop->generation++;
	} else
		WARN_ON(true);
	win->registered = false;
	if (compositor->modal == win)
		compositor->modal = NULL;
	win->next = NULL;
	spinlock_unlock_irqrestore(&compositor->lock, flags);
	window_end_scene_update(compositor);
	window_surface_free_detached(old_buffer, old_bo);
	free(win);
	return 0;
}

window_desktop*window_get_desktop(window*win){
	window_desktop*desktop=NULL;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor))return NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_valid_locked(win,compositor))
		desktop=window_desktop_get_locked(win->desktop,compositor);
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

int window_layer_mapped_area(window*win,area*mapped){
	area local;
	display_layer_info info;
	int r;
	if(unlikely(!win||!mapped||!win->layer))RET(EINVAL);
	if((r=display_layer_get_info(win->layer,&info))!=0)return r;
	local=(area){{0,0},{info.width,info.height}};
	if(!display_layer_map_area(display_from_device(win->compositor->display),win->layer,&local,mapped))RET(ERANGE);
	RET(0);
}

static void window_area_join(area*into,const area*extra){
	if(!into||!extra)return;
	if(extra->s.x<into->s.x)into->s.x=extra->s.x;
	if(extra->s.y<into->s.y)into->s.y=extra->s.y;
	if(extra->d.x>into->d.x)into->d.x=extra->d.x;
	if(extra->d.y>into->d.y)into->d.y=extra->d.y;
}

/* Keeps damage a busy output refused, and tells the worker to flush it when the output has room. */
static void window_flush_keep(window_compositor*compositor,const area*mapped,bool queue){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->registered){
		if(compositor->flush_valid)window_area_join(&compositor->flush_area,mapped);
		else compositor->flush_area=*mapped,compositor->flush_valid=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(queue&&compositor->flush_wq)queue_work(compositor->flush_wq,&compositor->flush_work);
}

/*
 * The thread that asked for a flush belongs to the window manager, which must
 * keep serving its clients, so a busy output never holds it: the damage is
 * kept and flushed from here once the output says it may have room.
 */
static void window_flush_worker(work_struct*work){
	window_compositor*compositor=container_of_work(work,window_compositor,flush_work);
	display_device*display=display_from_device(compositor->display);
	uint64_t deadline=timer_read_milliseconds()+WINDOW_FLUSH_WAIT_MS;
	unsigned waits=0,looked=0;
	for(;;){
		uint64_t epoch=display_compose_epoch(display),now;
		screen*scr;
		area damage,scanout;
		uintn_t flags;
		bool present;
		int r;
		flags=spinlock_lock_irqsave(&compositor->lock);
		present=compositor->present_pending&&!compositor->updating&&!compositor->committing;
		if(!compositor->registered||(!present&&!compositor->flush_valid)){
			/* The scene is being changed: what is owed goes out after that. */
			if(compositor->registered&&compositor->present_pending)
				(void)mod_delayed_work(system_wq,&compositor->replay_work,1);
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			return;
		}
		if(present)compositor->present_pending=false;
		else damage=compositor->flush_area,compositor->flush_valid=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		if(!present&&!display_area_to_scanout(display,&damage,&scanout))continue;
		scr=display_get_screen(compositor->display);
		if(!scr)r=ENODEV;
		else r=present?display_refresh(compositor->display):screen_refresh_replace(scr,&scanout);
		if(r!=EBUSY){
			/* Flushed, or refused for good: the next damage, if any, is looked at afresh. */
			if(scr)display_put_screen(scr);
			deadline=timer_read_milliseconds()+WINDOW_FLUSH_WAIT_MS;
			waits=looked=0;
			continue;
		}
		if(present){
			flags=spinlock_lock_irqsave(&compositor->lock);
			compositor->present_pending=true;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
		}else window_flush_keep(compositor,&damage,false);
		now=timer_read_milliseconds();
		if(now>=deadline){
			static unsigned give_ups;
			bool changing,flushing;
			flags=spinlock_lock_irqsave(&scr->lock);
			changing=scr->changing,flushing=scr->flushing;
			spinlock_unlock_irqrestore(&scr->lock,flags);
			display_put_screen(scr);
			if(__atomic_fetch_add(&give_ups,1,__ATOMIC_RELAXED)<24U)log_warn(
				"window-flush: gave up waits=%u changing=%d flushing=%d",
				waits,changing?1:0,flushing?1:0
			);
			/* What is owed is the display's now: nobody may come again to ask for it. */
			flags=spinlock_lock_irqsave(&compositor->lock);
			compositor->present_pending=compositor->flush_valid=false;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			display_redraw_later(display);
			return;
		}
		display_put_screen(scr);
		/* The output says when something that refused a flush ended, or its hardware pulsed. */
		display_compose_wait_refused(display,epoch,&looked,(unsigned)(deadline-now));
		waits++;
	}
}

static int window_flush_area(window_compositor*compositor,const area*mapped){
	screen*scr;
	int r;
	if(unlikely(!compositor||!mapped))RET(EINVAL);
	area scanout;
	scr=display_get_screen(compositor->display);
	if(!scr)RET(ENODEV);
	if(!display_area_to_scanout(display_from_device(compositor->display),mapped,&scanout)){
		display_put_screen(scr);
		RET(0);
	}
	(void)window_apply_pending_layer_states(compositor);
	r=screen_refresh_replace(scr,&scanout);
	display_put_screen(scr);
	if(r==EBUSY&&sched_is_enabled()){
		window_flush_keep(compositor,mapped,true);
		return 0;
	}
	/* Damage a busy output still holds goes out with this flush's success. */
	if(!r&&compositor->flush_wq&&(__atomic_load_n(&compositor->flush_valid,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&compositor->present_pending,__ATOMIC_ACQUIRE)))
		queue_work(compositor->flush_wq,&compositor->flush_work);
	return r;
}

static int window_refresh_mapped(
	window_compositor*compositor,const area*mapped,bool required
){
	(void)required;
	return window_flush_area(compositor,mapped);
}

/*
 * A framed window is two layers, so a manager moves it with two calls.
 * Refreshing after each one puts a frame on screen with the titlebar already
 * moved and the client still behind, which reads as tearing while dragging.
 * A deferred move only records its damage; the paired one flushes both
 * rectangles in a single composition.
 */
static int window_commit_transition(
	window*win,const area*old_area,bool defer
){
	window_compositor*compositor=win?win->compositor:NULL;
	area new_area,dirty;
	uintn_t flags;
	bool have_dirty=true;
	int r;
	if(unlikely(!compositor))RET(EINVAL);
	r=window_layer_mapped_area(win,&new_area);
	if(r==ERANGE){
		if(old_area)dirty=*old_area;
		else have_dirty=false;
	}else{
		if(r)return r;
		dirty=new_area;
		if(old_area)window_area_join(&dirty,old_area);
	}
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(have_dirty){
		if(compositor->deferred_valid)
			window_area_join(&dirty,&compositor->deferred);
		compositor->deferred=dirty;
		compositor->deferred_valid=true;
	}
	if(defer){
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		return 0;
	}
	have_dirty=compositor->deferred_valid;
	dirty=compositor->deferred;
	compositor->deferred_valid=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!have_dirty)return 0;
	return window_refresh_mapped(compositor,&dirty,false);
}

static bool window_transition_pending(window_compositor*compositor){
	uintn_t flags;
	bool pending;
	if(!compositor)return false;
	flags=spinlock_lock_irqsave(&compositor->lock);
	pending=compositor->deferred_valid;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return pending;
}

/* Drop damage a manager deferred but never paired, so it cannot go stale. */
void window_discard_deferred(window_compositor*compositor){
	area dirty;
	uintn_t flags;
	bool pending;
	if(!compositor)return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	pending=compositor->deferred_valid;
	dirty=compositor->deferred;
	compositor->deferred_valid=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(pending)(void)window_refresh_mapped(compositor,&dirty,false);
}

int window_refresh_transition(window*win,const area*old_area){
	return window_commit_transition(win,old_area,false);
}

int window_move(window*win,int64_t x,int64_t y){
	return window_move_deferred(win,x,y,false);
}

int window_move_deferred(window*win,int64_t x,int64_t y,bool defer){
	int r;
	unsigned spins=0;
	display_layer_state state;
	window_compositor*compositor=win?win->compositor:NULL;
	area old_area;
	bool have_old=false;
	if(unlikely(!win||!compositor))RET(EINVAL);
	/*
	 * The overlay cursor must move while a client present holds updating.
	 * begin_update would return EBUSY and leave the sprite parked.
	 */
	if(win->system_cursor){
		display_layer_info info;
		if((r=display_layer_get_info(win->layer,&info))!=0)return r;
		{
			static unsigned moves;
			if(__atomic_fetch_add(&moves,1,__ATOMIC_RELAXED)<8U)
				log_verb(
					"overlay-move: layer=%lld,%lld content=%zux%zu info=%zux%zu -> %lld,%lld",
					(long long)info.state.x,(long long)info.state.y,
					win->content.width,win->content.height,info.width,info.height,
					(long long)x,(long long)y
				);
		}
		return display_overlay_move(win->layer,x,y);
	}
	have_old=window_layer_mapped_area(win,&old_area)==0;
	for(;;){
		r=window_begin_update(win,&compositor);
		if(!r){
			r=window_read_layer_state(win,&state);
			if(!r&&state.x==x&&state.y==y){
				window_end_update(compositor);
				return 0;
			}
			if(!r){
				state.x=x;
				state.y=y;
				r=display_layer_set_state(win->layer,&state);
			}
			if(r)window_end_update(compositor);
			else window_end_scene_update(compositor);
		}
		if(r!=EBUSY||!sched_is_enabled()||spins>=WINDOW_TRANSACTION_RETRY_LIMIT)break;
		task_msleep(1);
		spins++;
	}
	if(r){
		if(spins)log_warn("window-move: id=%u r=%d spins=%u",win->id,r,spins);
		return r;
	}
	if (!state.visible && defer)
		return 0;
	r=window_commit_transition(win,have_old?&old_area:NULL,defer);
	if(r){
		log_warn("window-move: id=%u flush r=%d",win->id,r);
		return 0;
	}
	{
		static unsigned moves;
		if(__atomic_fetch_add(&moves,1,__ATOMIC_RELAXED)<16U)
			log_verb(
				"window-move: id=%u -> %lld,%lld",
				win->id,(long long)x,(long long)y
			);
	}
	return 0;
}

int window_transform(
	window*win,int64_t x,int64_t y,uint32_t width,uint32_t height,
	uint8_t opacity,uint32_t corner_radius,bool defer
){
	int r;
	unsigned spins=0;
	bool changed=false;
	display_layer_info info;
	display_layer_state state;
	window_compositor*compositor=win?win->compositor:NULL;
	area old_area;
	bool have_old=false;
	if(unlikely(!win||!compositor))RET(EINVAL);
	have_old=window_layer_mapped_area(win,&old_area)==0;
	for(;;){
		r=window_begin_update(win,&compositor);
		if(!r){
			r=display_layer_get_info(win->layer,&info);
			if(!r){
				display_layer_geometry geo={0};
				bool opaque=opacity==255&&!win->input_ignore;
				uint32_t radius=corner_radius?:(uint32_t)window_surface_corner_radius(
					info.width,info.height,win->border_width,info.format
				);
				state=info.state;
				if(width&&height&&(width!=info.width||height!=info.height)){
					geo=(display_layer_geometry){
						.source_width=(uint32_t)info.width,
						.source_height=(uint32_t)info.height,
						.destination_width=width,
						.destination_height=height,
					};
				}
				changed=state.x!=x||state.y!=y||
					state.opacity!=opacity||state.opaque!=opaque||
					state.corner_radius!=radius||
					memcmp(&state.geometry,&geo,sizeof(geo))!=0;
				if(changed){
					state.x=x;
					state.y=y;
					state.opacity=opacity;
					state.opaque=opaque;
					state.corner_radius=radius;
					state.geometry=geo;
					r=display_layer_set_state(win->layer,&state);
				}
			}
			if(r||!changed)window_end_update(compositor);
			else window_end_scene_update(compositor);
		}
		if(r!=EBUSY||!sched_is_enabled()||spins>=20U)break;
		task_msleep(1);
		spins++;
	}
	if (r || (!changed && defer) || (!state.visible && defer))
		return r;
	if(!changed&&!window_transition_pending(compositor))return 0;
	r=window_commit_transition(win,have_old?&old_area:NULL,defer);
	if(r==ERANGE)return 0;
	return r;
}

int window_move_opacity(window*win,int64_t x,int64_t y,uint8_t opacity,bool defer){
	return window_transform(win,x,y,0,0,opacity,0,defer);
}

int window_set_cursor(window*win,bool cursor){
	window_compositor*compositor;
	display_layer_state state;
	int r=window_begin_update(win,&compositor);
	if(r)return r;
	if(cursor&&!win->input_ignore)r=EINVAL;
	if(!r)r=window_read_layer_state(win,&state);
	if(!r){
		state.z=cursor?INT32_MAX:(int32_t)compositor->next_top_z;
		state.overlay=cursor;
		r=display_layer_set_state(win->layer,&state);
	}
	if(r){window_end_update(compositor);return r;}
	win->system_cursor=cursor;
	window_end_scene_update(compositor);
	return window_refresh_transition(win,NULL);
}

int window_set_modal(window*win,bool modal){
	window_compositor*compositor;
	display_layer_state state;
	uintn_t flags;
	int r=window_begin_update(win,&compositor);
	if(r)return r;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(modal&&compositor->modal&&compositor->modal!=win)r=EBUSY;
	else if(!modal&&compositor->modal&&compositor->modal!=win)r=EINVAL;
	else if(modal&&(!win->visible||win->desktop!=compositor->active_desktop||
		win->input_ignore||win->keyboard_focus_ignore))r=EINVAL;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r&&modal&&compositor->next_top_z>=INT32_MAX-2)r=window_order_normalize(compositor);
	if(!r)r=window_read_layer_state(win,&state);
	if(!r){
		state.z=modal?INT32_MAX-1:(int32_t)compositor->next_top_z;
		r=display_layer_set_state(win->layer,&state);
	}
	if(r){window_end_update(compositor);return r;}
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->modal=modal?win:NULL;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	window_end_scene_update(compositor);
	return window_refresh_transition(win,NULL);
}

static int window_set_visible_int(window *win, bool visible, bool flush)
{
	int r=0;
	uintn_t flags;
	bool need_flush=false;
	bool old_visible;
	display_layer_state state;
	window_compositor*owner=win?win->compositor:NULL;
	window_compositor*transaction=NULL;
	if(unlikely(!win||!owner))RET(EINVAL);
	r=window_begin_update(win,&transaction);
	if(r==EBUSY){
		flags=spinlock_lock_irqsave(&owner->lock);
		if(unlikely(!owner->registered||!window_valid_locked(win,owner)))r=ENODEV;
		else if(owner->modal==win&&!visible)r=EBUSY;
		else{
			if(!win->layer_state_pending)
				win->layer_state_old_visible=win->visible;
			if(win->visible!=visible){
				win->visible=visible;
				win->desktop->generation++;
			}
			win->layer_state_pending=true;
			win->layer_state_sequence=++owner->next_layer_state_sequence;
			r=0;
		}
		spinlock_unlock_irqrestore(&owner->lock,flags);
		if(!r)(void)mod_delayed_work(system_wq,&owner->replay_work,1);
		return r;
	}
	if(r)return r;
	/*
	 * Hit testing uses win->visible. Apply that before the scene update so a
	 * hidden fullscreen chrome window cannot steal grabs if compose is EBUSY.
	 */
	flags=spinlock_lock_irqsave(&owner->lock);
	old_visible=win->visible;
	if(unlikely(!owner->registered||!window_valid_locked(win,owner)))r=ENODEV;
	else if(owner->modal==win&&!visible)r=EBUSY;
	else if(win->visible!=visible){
		win->visible=visible;
		win->desktop->generation++;
	}
	spinlock_unlock_irqrestore(&owner->lock,flags);
	if(r){
		flags=spinlock_lock_irqsave(&owner->lock);
		window_rollback_visible_locked(win,visible);
		spinlock_unlock_irqrestore(&owner->lock,flags);
		window_end_update(transaction);
		goto update_error;
	}
	r=window_read_layer_state(win,&state);
	if(r){
		flags=spinlock_lock_irqsave(&owner->lock);
		window_rollback_visible_locked(win,visible);
		spinlock_unlock_irqrestore(&owner->lock,flags);
		window_end_update(transaction);
		goto update_error;
	}
	{
		bool shown=visible&&!win->content_pending&&
			win->desktop==transaction->active_desktop;
		need_flush=state.visible!=shown;
		state.visible=shown;
	}
	r=display_layer_set_state(win->layer,&state);
	if(r==EBUSY){
		flags=spinlock_lock_irqsave(&owner->lock);
		if(window_valid_locked(win,owner)){
			win->layer_state_old_visible=old_visible;
			win->layer_state_pending=true;
			win->layer_state_sequence=++owner->next_layer_state_sequence;
			r=0;
		}else r=ENODEV;
		spinlock_unlock_irqrestore(&owner->lock,flags);
		window_end_scene_update(transaction);
		return r;
	}
	if(r){
		flags=spinlock_lock_irqsave(&owner->lock);
		window_rollback_visible_locked(win,visible);
		spinlock_unlock_irqrestore(&owner->lock,flags);
		window_end_update(transaction);
		goto update_error;
	}
	window_end_scene_update(transaction);
	if (!need_flush || !flush)
		return 0;
	/*
	 * Force a compose of this window's mapped rect. Relying on leftover
	 * output dirty misses hides after an earlier full-screen flush.
	 */
	{
		area mapped;
		r=window_layer_mapped_area(win,&mapped);
		if(r==ERANGE)return 0;
		if(r)return r;
		r=window_flush_area(owner,&mapped);
	}
	if(r){
		log_warn(
			"window-visible: id=%u vis=%d flush r=%d",
			win->id,visible?1:0,r
		);
		/* The state is committed and remains dirty for the next compose. */
		return 0;
	}
	log_verb("window-visible: id=%u vis=%d",win->id,visible?1:0);
	return 0;
update_error:
	log_warn(
		"window-visible: id=%u vis=%d update r=%d",
		win->id,visible?1:0,r
	);
	return r;
}

int window_set_visible(window *win, bool visible)
{
	return window_set_visible_int(win, visible, true);
}

int window_set_content_pending_flush(window *win, bool pending, bool flush)
{
	uintn_t flags;
	bool visible = false, changed = false;
	window_compositor *owner = win ? win->compositor : NULL;

	if (unlikely(!win || !owner))
		RET(EINVAL);
	flags = spinlock_lock_irqsave(&owner->lock);
	if (unlikely(!owner->registered || !window_valid_locked(win, owner))) {
		spinlock_unlock_irqrestore(&owner->lock, flags);
		RET(ENODEV);
	}
	if (win->content_pending != pending) {
		win->content_pending = pending;
		changed = true;
	}
	visible = win->visible;
	spinlock_unlock_irqrestore(&owner->lock, flags);
	/* A hidden window's layer is already off; showing it later applies the gate. */
	if (!changed || !visible)
		return 0;
	return window_set_visible_int(win, true, flush);
}

int window_set_content_pending(window *win, bool pending)
{
	return window_set_content_pending_flush(win, pending, true);
}

int window_set_secure_input(window*win,bool secure){
	window_compositor*owner=win?win->compositor:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!win||!owner))RET(EINVAL);
	flags=spinlock_lock_irqsave(&owner->lock);
	if(unlikely(!owner->registered||!window_valid_locked(win,owner)))r=ENODEV;
	else win->secure_input=secure;
	spinlock_unlock_irqrestore(&owner->lock,flags);
	return r;
}

int window_set_opacity_deferred(window *win, uint8_t opacity, bool defer)
{
	int r;
	unsigned spins=0;
	bool changed=false;
	display_layer_state state;
	window_compositor*compositor;
	for(;;){
		r=window_begin_update(win,&compositor);
		if(!r){
			r=window_read_layer_state(win,&state);
			if(!r){
				bool opaque=opacity==255&&!win->input_ignore;
				changed=state.opacity!=opacity||state.opaque!=opaque;
				state.opacity=opacity;
				state.opaque=opaque;
				r=display_layer_set_state(win->layer,&state);
			}
			if(r)window_end_update(compositor);
			else window_end_scene_update(compositor);
		}
		if(r!=EBUSY||!sched_is_enabled()||spins>=WINDOW_TRANSACTION_RETRY_LIMIT)break;
		task_msleep(1);
		spins++;
	}
	if (r || !changed || !state.visible)
		return r;
	r = window_commit_transition(win, NULL, defer);
	if(r==ERANGE)return 0;
	if(r)log_warn(
		"window-opacity: id=%u flush r=%d spins=%u",
		win->id,r,spins
	);
	return r;
}

int window_set_opacity(window *win, uint8_t opacity)
{
	return window_set_opacity_deferred(win, opacity, false);
}

int window_set_solid(window *win, uint64_t generation, const uint32_t *argb)
{
	if (unlikely(!win || !win->layer))
		RET(EINVAL);
	if (argb && (win->border_width || win->cpu_exposed))
		return ENOTSUP;
	return display_layer_set_solid(win->layer, generation, argb);
}

static int window_restack(window*win,bool raise){
	int r=0;
	int32_t z=0;
	uint64_t sequence=0;
	uintn_t flags;
	unsigned spins=0;
	display_layer_state state;
	window_compositor*compositor=NULL;
	area mapped;
	for(;;){
		r=window_begin_update(win,&compositor);
		if(!r){
			r=window_read_layer_state(win,&state);
			if(!r&&!win->system_cursor&&win!=compositor->modal&&
				state.z==(raise?compositor->next_top_z-1:compositor->next_bottom_z+1)){
				window_end_update(compositor);
				return 0;
			}
			if(!r)r=window_layer_mapped_area(win,&mapped);
			if(!r)r=window_order_reserve(compositor,raise,false,&z,&sequence);
			if(!r){
				state.z=win->system_cursor?INT32_MAX:win==compositor->modal?INT32_MAX-1:z;
				r=display_layer_set_state(win->layer,&state);
				if(!r){
					flags=spinlock_lock_irqsave(&compositor->lock);
					if(raise)compositor->next_top_z=(int64_t)z+1;
					else compositor->next_bottom_z=(int64_t)z-1;
					spinlock_unlock_irqrestore(&compositor->lock,flags);
				}
			}
			if(r)window_end_update(compositor);
			else if(win->system_cursor)window_end_update(compositor);
			else window_end_scene_update(compositor);
		}
		if(r!=EBUSY||!sched_is_enabled()||spins>=WINDOW_TRANSACTION_RETRY_LIMIT)break;
		task_msleep(1);
		spins++;
	}
	if(r||win->system_cursor||!state.visible)return r;
	if(!compositor)RET(ENODEV);
	/*
	 * Hit testing already uses the new z. Scanout stays stale until this
	 * mapped rect is composed. Do not window_compositor_commit: that
	 * restacks every app surface and livelocks virtio-gpu.
	 */
	if((r=window_layer_mapped_area(win,&mapped))!=0)return r;
	r=window_refresh_mapped(compositor,&mapped,false);
	if(r){
		log_warn("window-restack: id=%u flush r=%d",win->id,r);
		/*
		 * z already changed. Failing the call makes the WM retry raise
		 * and can exit the manager. Hit-testing is already correct.
		 */
		return 0;
	}
	else{
		static unsigned restacks;
		if(__atomic_fetch_add(&restacks,1,__ATOMIC_RELAXED)<16U)
			log_verb("window-restack: id=%u raise=%d",win->id,raise?1:0);
	}
	return r;
}

int window_raise(window*win){
	return window_restack(win,true);
}

int window_lower(window*win){
	return window_restack(win,false);
}

bool window_ignores_input(const window*win){
	return win&&win->input_ignore;
}
