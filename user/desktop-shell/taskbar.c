/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"taskbar.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool desktop_shell_taskbar_fail_allocations;

void desktop_shell_taskbar_test_set_allocation_failure(bool enabled){
	desktop_shell_taskbar_fail_allocations=enabled;
}

void desktop_shell_taskbar_launch_reap(
	desktop_shell_taskbar_launches*launches,pid_t pid
){
	if(!launches||pid<=0)return;
	for(size_t index=0;index<launches->count;index++){
		if(launches->entries[index].pid!=pid)continue;
		launches->entries[index]=launches->entries[--launches->count];
		return;
	}
}

bool desktop_shell_taskbar_launch_pending(
	desktop_shell_taskbar_launches*launches,const char*program,uint64_t now_ms
){
	if(!launches||!program)return false;
	for(size_t index=0;index<launches->count;){
		struct desktop_shell_taskbar_pending_launch*entry=&launches->entries[index];
		if(entry->deadline_ms&&now_ms>=entry->deadline_ms){
			desktop_shell_taskbar_launch_reap(launches,entry->pid);
			continue;
		}
		if(!strcmp(entry->program,program))return true;
		index++;
	}
	return false;
}

void desktop_shell_taskbar_launch_add(
	desktop_shell_taskbar_launches*launches,const char*program,pid_t pid,
	uint64_t deadline_ms
){
	if(!launches||!program||pid<=0||launches->count>=DESKTOP_SHELL_TASKBAR_PENDING_MAX||
		desktop_shell_taskbar_launch_pending(launches,program,0))return;
	launches->entries[launches->count++]=(struct desktop_shell_taskbar_pending_launch){
		.program=program,.pid=pid,.deadline_ms=deadline_ms,
	};
}

void desktop_shell_taskbar_launch_reconcile(
	desktop_shell_taskbar_launches*launches,
	const struct wm_window_info*windows,size_t count,uint64_t now_ms
){
	if(!launches)return;
	for(size_t index=0;index<launches->count;){
		pid_t pid=launches->entries[index].pid;
		bool shown=false;
		if(launches->entries[index].deadline_ms&&
			now_ms>=launches->entries[index].deadline_ms){
			desktop_shell_taskbar_launch_reap(launches,pid);
			continue;
		}
		for(size_t window=0;window<count;window++)
			if(windows[window].owner_pid==pid){shown=true;break;}
		if(shown){desktop_shell_taskbar_launch_reap(launches,pid);continue;}
		index++;
	}
}

static int desktop_shell_taskbar_reserve(
	desktop_shell_taskbar*bar,size_t required
){
	desktop_shell_taskbar_item*items;
	size_t capacity;
	if(required<=bar->capacity)return 0;
	if(desktop_shell_taskbar_fail_allocations){errno=ENOMEM;return -1;}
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
	if(window->application[0]&&app->id&&app->id[0])
		return !strcmp(app->id,window->application);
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
		if(window_count>SIZE_MAX/sizeof(*used)){errno=EOVERFLOW;goto fail;}
		if(!(used=calloc(window_count,sizeof(*used))))goto fail;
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
	desktop_shell_taskbar_clear(bar);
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
	(void)previous_id;
	if(!bar||!bar->count||!windows)return SIZE_MAX;
	for(size_t index=0;index<bar->count;index++){
		const desktop_shell_taskbar_item*item=&bar->items[index];
		const struct wm_window_info*window;
		if(item->window_index>=window_count)continue;
		window=&windows[item->window_index];
		if((window->flags&(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))==
			(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))return index;
	}
	return SIZE_MAX;
}

bool desktop_shell_taskbar_find_window_index(
	const struct wm_window_info*windows,size_t window_count,uint32_t id,
	uint32_t desktop,size_t*index
){
	if(!windows||!index||!id)return false;
	for(size_t current=0;current<window_count;current++){
		if(windows[current].id!=id||windows[current].desktop_id!=desktop)continue;
		*index=current;
		return true;
	}
	return false;
}

enum desktop_shell_taskbar_action desktop_shell_taskbar_action_for(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t active_id
){
	if(!item)return DESKTOP_SHELL_TASKBAR_LAUNCH;
	if(item->window_index>=window_count||!windows)
		return DESKTOP_SHELL_TASKBAR_LAUNCH;
	if(!windows[item->window_index].id)return DESKTOP_SHELL_TASKBAR_LAUNCH;
	if((windows[item->window_index].flags&(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))==
		(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED))
		return DESKTOP_SHELL_TASKBAR_MINIMIZE;
	(void)active_id;
	return DESKTOP_SHELL_TASKBAR_ACTIVATE;
}

enum desktop_shell_taskbar_action desktop_shell_taskbar_action_for_focus(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_focus_id,uint32_t current_focus_id
){
	const struct wm_window_info*window;
	if(!item||item->window_index>=window_count||!windows)
		return DESKTOP_SHELL_TASKBAR_LAUNCH;
	window=&windows[item->window_index];
	if(!window->id||(window->flags&WINDOW_STATE_VISIBLE)==0)
		return DESKTOP_SHELL_TASKBAR_LAUNCH;
	/* A shell focus handoff leaves current_focus_id empty; preserve the press focus. */
	if(current_focus_id==window->id||
		(!current_focus_id&&previous_focus_id==window->id))
		return DESKTOP_SHELL_TASKBAR_MINIMIZE;
	return DESKTOP_SHELL_TASKBAR_ACTIVATE;
}

int desktop_shell_taskbar_minimize_if_pressed(
	const desktop_shell_taskbar_item*item,const struct wm_window_info*windows,
	size_t window_count,uint32_t previous_focus_id,uint32_t current_focus_id,
	desktop_shell_taskbar_minimize_fn minimize,void*opaque,bool*did_minimize
){
	enum desktop_shell_taskbar_action action;
	uint32_t id;
	if(did_minimize)*did_minimize=false;
	action=desktop_shell_taskbar_action_for_focus(
		item,windows,window_count,previous_focus_id,current_focus_id
	);
	if(action!=DESKTOP_SHELL_TASKBAR_MINIMIZE)return 0;
	if(!item||item->window_index>=window_count||!windows||!minimize){
		errno=EINVAL;
		return -1;
	}
	id=windows[item->window_index].id;
	if(minimize(id,opaque)<0)return -1;
	if(did_minimize)*did_minimize=true;
	return 0;
}
