/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"taskbar.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int desktop_shell_taskbar_reserve(
	desktop_shell_taskbar*bar,size_t required
){
	desktop_shell_taskbar_item*items;
	size_t capacity;
	if(required<=bar->capacity)return 0;
	capacity=bar->capacity?:8U;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	if(!(items=realloc(bar->items,capacity*sizeof(*items))))return -1;
	bar->items=items,bar->capacity=capacity;
	return 0;
}

static bool desktop_shell_taskbar_title_matches(
	const desktop_shell_launcher_app*app,const struct wm_window_info*window
){
	const char*title;
	if(!app||!window||!window->title[0])return false;
	title=desktop_shell_launcher_app_title(app);
	return (title&&title[0]&&!strcmp(title,window->title))||
		(app->name&&app->name[0]&&!strcmp(app->name,window->title));
}

static bool desktop_shell_taskbar_window_allowed(
	const struct wm_window_info*window,uint32_t desktop
){
	return window&&window->desktop_id==desktop;
}

int desktop_shell_taskbar_build(
	desktop_shell_taskbar*bar,const desktop_shell_launcher_apps*apps,
	size_t pinned_count,const struct wm_window_info*windows,size_t window_count,
	uint32_t desktop
){
	bool*used=NULL;
	if(!bar||!apps||(window_count&&!windows)||pinned_count>apps->count){
		errno=EINVAL;
		return -1;
	}
	bar->count=0;
	if(window_count){
		if(window_count>SIZE_MAX/sizeof(*used)){errno=EOVERFLOW;return -1;}
		if(!(used=calloc(window_count,sizeof(*used))))return -1;
	}
	for(size_t app_index=0;app_index<pinned_count;app_index++){
		desktop_shell_taskbar_item item={
			.app_index=app_index,.window_index=SIZE_MAX,
		};
		for(size_t window_index=0;window_index<window_count;window_index++){
			if(used[window_index]||!desktop_shell_taskbar_window_allowed(
				&windows[window_index],desktop
			)||!desktop_shell_taskbar_title_matches(
				&apps->items[app_index],&windows[window_index]))continue;
			item.window_index=window_index;
			used[window_index]=true;
			break;
		}
		if(desktop_shell_taskbar_reserve(bar,bar->count+1U)<0)goto fail;
		bar->items[bar->count++]=item;
	}
	for(size_t window_index=0;window_index<window_count;window_index++){
		if(used[window_index]||!desktop_shell_taskbar_window_allowed(
			&windows[window_index],desktop))continue;
		if(desktop_shell_taskbar_reserve(bar,bar->count+1U)<0)goto fail;
		bar->items[bar->count++]=(desktop_shell_taskbar_item){
			.app_index=SIZE_MAX,.window_index=window_index,
		};
	}
	free(used);
	return 0;
fail:
	free(used);
	bar->count=0;
	return -1;
}

void desktop_shell_taskbar_clear(desktop_shell_taskbar*bar){
	if(!bar)return;
	free(bar->items);
	*bar=(desktop_shell_taskbar){0};
}

size_t desktop_shell_taskbar_item_active_index(
	const desktop_shell_taskbar*bar,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_id
){
	size_t previous=SIZE_MAX;
	if(!bar||!bar->count||!windows)return SIZE_MAX;
	for(size_t index=0;index<bar->count;index++){
		const desktop_shell_taskbar_item*item=&bar->items[index];
		const struct wm_window_info*window;
		if(item->window_index>=window_count)continue;
		window=&windows[item->window_index];
		if((window->flags&(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))==
			(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))return index;
		if(window->id==previous_id&&(window->flags&WINDOW_STATE_VISIBLE))
			previous=index;
	}
	return previous;
}

enum desktop_shell_taskbar_action desktop_shell_taskbar_action_for(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t active_id
){
	if(!item)return DESKTOP_SHELL_TASKBAR_LAUNCH;
	if(item->window_index>=window_count||!windows)
		return DESKTOP_SHELL_TASKBAR_LAUNCH;
	if(!windows[item->window_index].id)return DESKTOP_SHELL_TASKBAR_LAUNCH;
	return windows[item->window_index].id==active_id?
		DESKTOP_SHELL_TASKBAR_MINIMIZE:DESKTOP_SHELL_TASKBAR_ACTIVATE;
}
