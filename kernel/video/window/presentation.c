/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Window commit, presentation, and hit-testing operations.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/task/task-api.h>
#define TAG "window"
#include<kernel/core/log.h>
#include<kernel/video/window.h>
#include"window-private.h"

#define WINDOW_PRESENT_RETRY_LIMIT 2000U

static int window_present_retry_wait(unsigned*retries){
	int r;
	if(!sched_is_enabled()||*retries>=WINDOW_PRESENT_RETRY_LIMIT)return EBUSY;
	if((r=task_msleep_interruptible(1))!=0)return r;
	(*retries)++;
	return 0;
}

int window_damage(window*win,const area*dirty){
	screen*scr=window_surface_screen(win);
	if(unlikely(!scr||!dirty))RET(EINVAL);
	return screen_mark_dirty(scr,dirty);
}

static int window_upload_int(
	window*win,const void*buffer,size_t buffer_size,
	size_t stride,const area*dirty,gfx_bo*bo,bool swap
){
	window_compositor*compositor;
	unsigned retries=0;
	int r,wait;
	for(;;){
		void *old_buffer = NULL;
		gfx_bo *old_bo = NULL;

		if((r=window_begin_update(win,&compositor))==0){
			r = window_surface_upload(
				win, buffer, buffer_size, stride, dirty,
				bo, swap, &old_buffer, &old_bo
			);
			window_end_update(compositor);
			/* Release detached storage outside compositor->updating. */
			if (old_bo || old_buffer)
				window_surface_free_detached(old_buffer, old_bo);
		}
		if(r!=EBUSY)return r;
		if((wait=window_present_retry_wait(&retries))!=0)return wait;
	}
}

int window_upload(window*win,const void*buffer,size_t size,size_t stride,const area*dirty){
	return window_upload_int(win,buffer,size,stride,dirty,NULL,false);
}

int window_upload_bo(window*win,gfx_bo*bo,const area*dirty){
	if(!bo)return EINVAL;
	return window_upload_int(win,bo->cpu,bo->size,bo->stride,dirty,bo,false);
}

int window_upload_bo_swap(window*win,gfx_bo*bo,const area*dirty){
	if(!bo)return EINVAL;
	return window_upload_int(win,bo->cpu,bo->size,bo->stride,dirty,bo,true);
}

int window_begin_commit(
	window_compositor*compositor,window*win,display_layer**layer
){
	int r=0;
	uintn_t flags;
	if(layer)*layer=NULL;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(win&&!window_valid_locked(win,compositor))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		compositor->committing=true;
		if(layer&&win)*layer=win->layer;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

void window_end_commit(window_compositor*compositor){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(window_apply_pending_layer_states(compositor))
		window_present_pending(compositor);
}

int window_compositor_commit(window_compositor*compositor){
	int r=0;
	size_t count=0;
	window**windows=NULL;
	if((r=window_begin_commit(compositor,NULL,NULL))!=0)return r;
	if(window_apply_pending_layer_states(compositor))r=display_refresh(compositor->display);
	if(!r)r=window_surfaces_prepare(compositor,&windows,&count);
	if(!r)r=display_refresh(compositor->display);
	window_surfaces_finish(windows,count,!r);
	free(windows);
	window_end_commit(compositor);
	if(window_apply_pending_layer_states(compositor)){
		int refresh=display_refresh(compositor->display);
		if(!r)r=refresh;
	}
	return r;
}

int window_compositor_commit_full(window_compositor*compositor){
	screen*output;
	area full;
	int r;
	if(unlikely(!compositor||!compositor->display))return EINVAL;
	if(!(output=display_get_screen(compositor->display)))return ENODEV;
	full=(area){{0,0},{output->width,output->height}};
	r=screen_mark_dirty(output,&full);
	display_put_screen(output);
	if(r)return r;
	return window_compositor_commit(compositor);
}

int window_present(window*win,const area*dirty){
	screen*scr=window_surface_screen(win);
	area full;
	unsigned retries=0;
	int r,wait;
	if(unlikely(!scr))RET(ENODEV);
	/* Ensure any pending visibility unmask finishes before this present composes. */
	while (__atomic_load_n(&win->layer_state_pending, __ATOMIC_ACQUIRE)) {
		(void)window_apply_pending_layer_states(win->compositor);
		if (!__atomic_load_n(&win->layer_state_pending, __ATOMIC_ACQUIRE))
			break;
		wait = window_present_retry_wait(&retries);
		if (wait != 0)
			return wait;
	}
	retries = 0;
	if(!dirty){
		full=(area){{0,0},{scr->width,scr->height}};
		dirty=&full;
	}
	{
		static unsigned presents;
		uint64_t w=dirty->d.x>dirty->s.x?dirty->d.x-dirty->s.x:0;
		uint64_t h=dirty->d.y>dirty->s.y?dirty->d.y-dirty->s.y:0;
		if(presents<24U||w>64U||h>64U){
			if(presents<40U)
				log_verb(
					"window-present: id=%u ignore=%d %llux%llu dirty=%llu,%llu %llux%llu",
					win->id,win->input_ignore?1:0,
					(unsigned long long)scr->width,(unsigned long long)scr->height,
					(unsigned long long)dirty->s.x,(unsigned long long)dirty->s.y,
					(unsigned long long)w,(unsigned long long)h
				);
			presents++;
		}
	}
	for(;;){
		r=screen_refresh(scr,dirty);
		if(r!=EBUSY)return r;
		if((wait=window_present_retry_wait(&retries))!=0)return wait;
	}
}

static bool window_contains(
	const window_info*info,int64_t x,int64_t y,
	uint64_t*local_x,uint64_t*local_y
){
	uint64_t offset_x;
	uint64_t offset_y;
	if(
		!info->config.visible||!info->config.opacity||
		x<info->config.x||y<info->config.y
	)return false;
	offset_x=(uint64_t)x-(uint64_t)info->config.x;
	offset_y=(uint64_t)y-(uint64_t)info->config.y;
	if(offset_x>=info->frame_width||offset_y>=info->frame_height)return false;
	if(local_x)*local_x=offset_x;
	if(local_y)*local_y=offset_y;
	return true;
}

static uint32_t window_hit_region(
	const window_info*info,uint64_t x,uint64_t y
){
	uint32_t region=0;
	size_t border=info->config.border_width;
	if(x<border)region|=WINDOW_HIT_BORDER_LEFT;
	else if(x>=info->frame_width-border)region|=WINDOW_HIT_BORDER_RIGHT;
	if(y<border)region|=WINDOW_HIT_BORDER_TOP;
	else if(y>=info->frame_height-border)region|=WINDOW_HIT_BORDER_BOTTOM;
	return region?:WINDOW_HIT_CLIENT;
}

int window_hit_test_locked(
	window_compositor*compositor,int64_t x,int64_t y,
	window**target,window_hit_info*info
){
	int r=ENOENT;
	int32_t best_z=INT32_MIN;
	uint64_t best_sequence=0;
	uint64_t local_x,local_y;
	display_layer_info layer;
	window_info current;
	if(target)*target=NULL;
	if(unlikely(!compositor||!info))RET(EINVAL);
	if(!window_output_pixel_allowed(compositor->display,x,y))return ENOENT;
	for(window*win=compositor->windows;win;win=win->next){
		if(
			!win->registered||win->input_ignore||
			win->desktop!=compositor->active_desktop||
			display_layer_get_info(win->layer,&layer)!=0
		)continue;
		window_info_from_layer(win,&layer,&current);
		if(!window_contains(&current,x,y,&local_x,&local_y))continue;
		if(
			r==ENOENT||current.z>best_z||
			(current.z==best_z&&win->sequence>best_sequence)
		){
			*info=(window_hit_info){
				.window=current,
				.local_x=(int64_t)local_x-
					(int64_t)current.config.border_width,
				.local_y=(int64_t)local_y-
					(int64_t)current.config.border_width,
				.region=window_hit_region(&current,local_x,local_y),
			};
			if(target)*target=win;
			r=0;
			best_z=current.z;
			best_sequence=win->sequence;
		}
	}
	return r;
}

int window_compositor_hit_test_detailed(
	window_compositor*compositor,int64_t x,int64_t y,
	window_hit_info*info
){
	int r;
	uintn_t flags;
	if(unlikely(!compositor||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->updating))r=EBUSY;
	else r=window_hit_test_locked(compositor,x,y,NULL,info);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

int window_compositor_hit_test(
	window_compositor*compositor,int64_t x,int64_t y,window_info*info
){
	int r;
	window_hit_info hit;
	if(unlikely(!info))RET(EINVAL);
	if((r=window_compositor_hit_test_detailed(
		compositor,x,y,&hit
	))==0)*info=hit.window;
	return r;
}
