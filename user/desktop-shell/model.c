/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"search-query.h"
#include<gui/desktop-shell.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static int shell_error(gui_desktop_shell*shell,int error){
	if(shell)shell->last_error=error;
	errno=error;
	return -1;
}

static int shell_copy_text(char*destination,size_t capacity,const char*source){
	size_t length;
	if(!destination||!capacity||!source||!source[0]){errno=EINVAL;return -1;}
	length=strlen(source);
	if(length>=capacity){errno=ENAMETOOLONG;return -1;}
	memset(destination,0,capacity);
	memcpy(destination,source,length+1);
	return 0;
}

static unsigned char shell_ascii_fold(unsigned char value){
	if(value>='A'&&value<='Z')return (unsigned char)(value-'A'+'a');
	return value;
}

static bool shell_name_matches(const char*name,const char*query){
	if(!query[0])return true;
	for(size_t start=0;name[start];start++){
		size_t offset=0;
		while(query[offset]&&name[start+offset]&&
			shell_ascii_fold((unsigned char)name[start+offset])==
			shell_ascii_fold((unsigned char)query[offset]))offset++;
		if(!query[offset])return true;
	}
	return false;
}

static void shell_filter_apps(gui_desktop_shell*shell,bool reset_selection){
	size_t selected=GUI_DESKTOP_SHELL_NO_INDEX;
	if(reset_selection)shell->launcher_page=0;
	if(!reset_selection&&shell->launcher_selection<shell->launcher_match_count)
		selected=shell->launcher_matches[shell->launcher_selection];
	shell->launcher_match_count=0;
	for(size_t index=0;index<shell->app_count;index++)if(
		shell_name_matches(
			shell->apps[index].name,
			desktop_shell_search_query_text(shell->launcher_query)
		)
	)shell->launcher_matches[shell->launcher_match_count++]=index;
	shell->launcher_selection=shell->launcher_match_count?0:GUI_DESKTOP_SHELL_NO_INDEX;
	if(selected!=GUI_DESKTOP_SHELL_NO_INDEX)for(
		size_t match=0;match<shell->launcher_match_count;match++
	)if(shell->launcher_matches[match]==selected){
		shell->launcher_selection=match;
		break;
	}
}

static void shell_reset_launcher(gui_desktop_shell*shell){
	desktop_shell_search_query_clear(shell->launcher_query,&shell->launcher_query_length);
	shell_filter_apps(shell,true);
}

static size_t shell_desktop_index(const gui_desktop_shell*shell,uint32_t id){
	for(size_t index=0;index<shell->desktop_count;index++)
		if(shell->desktops[index]==id)return index;
	return GUI_DESKTOP_SHELL_NO_INDEX;
}

static size_t shell_task_index(const gui_desktop_shell*shell,uint32_t id){
	for(size_t index=0;index<shell->task_count;index++)
		if(shell->tasks[index].id==id)return index;
	return GUI_DESKTOP_SHELL_NO_INDEX;
}

static size_t shell_window_index(const gui_desktop_shell*shell,uint32_t id){
	for(size_t index=0;index<shell->task_count;index++)
		if(shell->tasks[index].window_id==id)return index;
	return GUI_DESKTOP_SHELL_NO_INDEX;
}

static int shell_reserve_apps(gui_desktop_shell*shell,size_t required){
	gui_desktop_shell_app*apps;
	gui_rect*frames,*desktop_frames;
	size_t*matches;
	size_t capacity;
	if(required<=shell->app_capacity)return 0;
	capacity=shell->app_capacity?:GUI_DESKTOP_SHELL_INITIAL_APPS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*apps)||capacity>SIZE_MAX/sizeof(*frames)||
		capacity>SIZE_MAX/sizeof(*matches))return shell_error(shell,EOVERFLOW);
	if(!(apps=calloc(capacity,sizeof(*apps))))return shell_error(shell,ENOMEM);
	if(!(frames=calloc(capacity,sizeof(*frames)))){
		free(apps);
		return shell_error(shell,ENOMEM);
	}
	if(!(desktop_frames=calloc(capacity,sizeof(*desktop_frames)))){
		free(apps),free(frames);
		return shell_error(shell,ENOMEM);
	}
	if(!(matches=calloc(capacity,sizeof(*matches)))){
		free(apps),free(frames),free(desktop_frames);
		return shell_error(shell,ENOMEM);
	}
	if(shell->app_count){
		memcpy(apps,shell->apps,shell->app_count*sizeof(*apps));
		memcpy(frames,shell->app_frames,shell->app_count*sizeof(*frames));
		memcpy(desktop_frames,shell->desktop_app_frames,shell->app_count*sizeof(*desktop_frames));
	}
	if(shell->launcher_match_count)
		memcpy(matches,shell->launcher_matches,shell->launcher_match_count*sizeof(*matches));
	if(shell->apps!=shell->app_storage)free(shell->apps);
	if(shell->app_frames!=shell->app_frame_storage)free(shell->app_frames);
	if(shell->desktop_app_frames!=shell->desktop_app_frame_storage)free(shell->desktop_app_frames);
	if(shell->launcher_matches!=shell->launcher_match_storage)free(shell->launcher_matches);
	shell->apps=apps,shell->app_frames=frames,shell->desktop_app_frames=desktop_frames;
	shell->launcher_matches=matches,shell->app_capacity=capacity;
	shell->layout.apps=frames,shell->layout.desktop_apps=desktop_frames;
	return 0;
}

static int shell_reserve_tasks(gui_desktop_shell*shell,size_t required){
	gui_desktop_shell_task*tasks;
	gui_rect*frames,*close_frames;
	size_t capacity;
	if(required<=shell->task_capacity)return 0;
	capacity=shell->task_capacity?:GUI_DESKTOP_SHELL_INITIAL_TASKS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2)return shell_error(shell,EOVERFLOW);
		capacity*=2;
	}
	if(capacity>SIZE_MAX/sizeof(*tasks)||capacity>SIZE_MAX/sizeof(*frames))
		return shell_error(shell,EOVERFLOW);
	if(!(tasks=malloc(capacity*sizeof(*tasks))))return shell_error(shell,ENOMEM);
	if(!(frames=malloc(capacity*sizeof(*frames)))){
		free(tasks);
		return shell_error(shell,ENOMEM);
	}
	if(!(close_frames=malloc(capacity*sizeof(*close_frames)))){
		free(tasks),free(frames);
		return shell_error(shell,ENOMEM);
	}
	memset(tasks,0,capacity*sizeof(*tasks));
	memset(frames,0,capacity*sizeof(*frames));
	memset(close_frames,0,capacity*sizeof(*close_frames));
	if(shell->task_count){
		memcpy(tasks,shell->tasks,shell->task_count*sizeof(*tasks));
		memcpy(frames,shell->task_frames,shell->task_count*sizeof(*frames));
		memcpy(close_frames,shell->task_close_frames,shell->task_count*sizeof(*close_frames));
	}
	free(shell->tasks);
	free(shell->task_frames);
	free(shell->task_close_frames);
	shell->tasks=tasks,shell->task_frames=frames,shell->task_close_frames=close_frames;
	shell->task_capacity=capacity;
	return 0;
}

static int shell_reserve_next_task(gui_desktop_shell*shell){
	if(shell->task_count==SIZE_MAX)return shell_error(shell,EOVERFLOW);
	return shell_reserve_tasks(shell,shell->task_count+1);
}

static int shell_reserve_desktops(gui_desktop_shell*shell,size_t required){
	uint32_t*desktops;
	gui_rect*frames;
	size_t capacity;
	if(required<=shell->desktop_capacity)return 0;
	capacity=shell->desktop_capacity?:GUI_DESKTOP_SHELL_INITIAL_DESKTOPS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U)return shell_error(shell,EOVERFLOW);
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*desktops)||capacity>SIZE_MAX/sizeof(*frames))
		return shell_error(shell,EOVERFLOW);
	if(!(desktops=malloc(capacity*sizeof(*desktops))))return shell_error(shell,ENOMEM);
	if(!(frames=malloc(capacity*sizeof(*frames)))){
		free(desktops);
		return shell_error(shell,ENOMEM);
	}
	memset(desktops,0,capacity*sizeof(*desktops));
	memset(frames,0,capacity*sizeof(*frames));
	if(shell->desktop_count)
		memcpy(desktops,shell->desktops,shell->desktop_count*sizeof(*desktops));
	if(shell->desktops!=shell->desktop_storage)free(shell->desktops);
	if(shell->desktop_frames!=shell->desktop_frame_storage)free(shell->desktop_frames);
	shell->desktops=desktops,shell->desktop_frames=frames,shell->desktop_capacity=capacity;
	shell->layout.desktops=frames;
	return 0;
}

static uint32_t shell_allocate_task_id(gui_desktop_shell*shell,uint32_t preferred){
	uint32_t candidate=preferred;
	if(candidate!=WINDOW_UAPI_ID_AUTO&&shell_task_index(shell,candidate)==GUI_DESKTOP_SHELL_NO_INDEX)
		return candidate;
	for(size_t attempt=0;attempt<=shell->task_count;attempt++){
		candidate=shell->next_task_id++;
		if(candidate==WINDOW_UAPI_ID_AUTO)candidate=shell->next_task_id++;
		if(shell_task_index(shell,candidate)==GUI_DESKTOP_SHELL_NO_INDEX)return candidate;
	}
	return WINDOW_UAPI_ID_AUTO;
}

static void shell_stop_launched_task(gui_desktop_shell*shell,uint32_t owner_id){
	gui_desktop_shell_task task={
		.window_id=WINDOW_UAPI_ID_AUTO,
		.owner_pid=owner_id<=INT32_MAX?(int32_t)owner_id:0,
	};
	if(shell->backend&&shell->backend->close_task&&task.owner_pid>0)
		(void)shell->backend->close_task(shell->backend_opaque,&task);
}

static void shell_adjust_task_hit(gui_desktop_shell_hit*hit,size_t removed){
	if(hit->kind!=GUI_DESKTOP_SHELL_HIT_TASK&&hit->kind!=GUI_DESKTOP_SHELL_HIT_TASK_CLOSE)return;
	if(hit->index==removed)*hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
	else if(hit->index>removed)hit->index--;
}

static int shell_remove_task_index(gui_desktop_shell*shell,size_t index){
	if(index>=shell->task_count)return shell_error(shell,ENOENT);
	free(shell->tasks[index].title);
	if(index+1<shell->task_count)memmove(
		&shell->tasks[index],&shell->tasks[index+1],
		(shell->task_count-index-1)*sizeof(shell->tasks[0])
	);
	shell->task_count--;
	memset(&shell->tasks[shell->task_count],0,sizeof(shell->tasks[0]));
	memset(&shell->task_frames[shell->task_count],0,sizeof(shell->task_frames[0]));
	memset(&shell->task_close_frames[shell->task_count],0,sizeof(shell->task_close_frames[0]));
	shell_adjust_task_hit(&shell->hover,index);
	shell_adjust_task_hit(&shell->pressed,index);
	if(shell->active_task==index)shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
	else if(shell->active_task!=GUI_DESKTOP_SHELL_NO_INDEX&&shell->active_task>index)
		shell->active_task--;
	if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP&&
		shell->active_task==GUI_DESKTOP_SHELL_NO_INDEX)
		shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
	if(shell->active_task==GUI_DESKTOP_SHELL_NO_INDEX)
		shell->task_page_follow_active=false;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static void shell_theme_apply(gui_desktop_shell*shell){
	gui_theme_default(&shell->theme);
	switch(shell->theme_variant){
	case GUI_DESKTOP_SHELL_THEME_DARK:
		break;
	case GUI_DESKTOP_SHELL_THEME_LIGHT:
		shell->theme.background=GUI_COLOR(238,241,245,255);
		shell->theme.surface=GUI_COLOR(255,255,255,255);
		shell->theme.surface_alt=GUI_COLOR(220,225,232,255);
		shell->theme.foreground=GUI_COLOR(26,30,36,255);
		shell->theme.muted=GUI_COLOR(91,99,112,255);
		shell->theme.accent=GUI_COLOR(0,104,184,255);
		shell->theme.accent_text=GUI_COLOR_WHITE;
		shell->theme.border=GUI_COLOR(151,160,173,255);
		shell->theme.focus=GUI_COLOR(195,91,0,255);
		break;
	case GUI_DESKTOP_SHELL_THEME_HIGH_CONTRAST:
		gui_theme_high_contrast(&shell->theme,true);
		break;
	}
	(void)gui_theme_set_density(
		&shell->theme,
		shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE?GUI_THEME_TOUCH:GUI_THEME_DESKTOP
	);
}

void gui_desktop_shell_init(gui_desktop_shell*shell){
	if(!shell)return;
	memset(shell,0,sizeof(*shell));
	shell->requested_mode=GUI_DESKTOP_SHELL_MODE_AUTO;
	shell->mode=GUI_DESKTOP_SHELL_MODE_DESKTOP;
	shell->theme_variant=GUI_DESKTOP_SHELL_THEME_DARK;
	shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
	shell->apps=shell->app_storage;
	shell->app_frames=shell->app_frame_storage;
	shell->desktop_app_frames=shell->desktop_app_frame_storage;
	shell->launcher_matches=shell->launcher_match_storage;
	shell->app_capacity=GUI_DESKTOP_SHELL_INITIAL_APPS;
	shell->desktops=shell->desktop_storage;
	shell->desktop_frames=shell->desktop_frame_storage;
	shell->desktop_capacity=GUI_DESKTOP_SHELL_INITIAL_DESKTOPS;
	shell->layout.apps=shell->app_frames;
	shell->layout.desktop_apps=shell->desktop_app_frames;
	shell->layout.desktops=shell->desktop_frames;
	shell->desktops[0]=0;
	shell->desktop_count=1;
	shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
	shell->launcher_selection=GUI_DESKTOP_SHELL_NO_INDEX;
	shell->next_task_id=1;
	shell->hover=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
	shell->pressed=shell->hover;
	shell->running=true,shell->dirty=true;
	shell_theme_apply(shell);
}

void gui_desktop_shell_destroy(gui_desktop_shell*shell){
	if(!shell)return;
	if(shell->apps)for(size_t index=0;index<shell->app_count;index++){
		free(shell->apps[index].name);
		free(shell->apps[index].command);
	}
	if(shell->apps!=shell->app_storage)free(shell->apps);
	if(shell->app_frames!=shell->app_frame_storage)free(shell->app_frames);
	if(shell->desktop_app_frames!=shell->desktop_app_frame_storage)free(shell->desktop_app_frames);
	if(shell->launcher_matches!=shell->launcher_match_storage)free(shell->launcher_matches);
	if(shell->tasks)for(size_t index=0;index<shell->task_count;index++)
		free(shell->tasks[index].title);
	free(shell->tasks);
	free(shell->task_frames);
	free(shell->task_close_frames);
	if(shell->desktops!=shell->desktop_storage)free(shell->desktops);
	if(shell->desktop_frames!=shell->desktop_frame_storage)free(shell->desktop_frames);
	desktop_shell_search_query_destroy(
		&shell->launcher_query,&shell->launcher_query_length,
		&shell->launcher_query_capacity
	);
	memset(shell,0,sizeof(*shell));
}

int gui_desktop_shell_set_backend(
	gui_desktop_shell*shell,const gui_desktop_shell_backend*backend,void*opaque
){
	if(!shell)return shell_error(NULL,EINVAL);
	shell->backend=backend,shell->backend_opaque=opaque;
	return 0;
}

int gui_desktop_shell_configure(
	gui_desktop_shell*shell,uint32_t width,uint32_t height,
	gui_desktop_shell_mode mode
){
	if(!shell||mode>GUI_DESKTOP_SHELL_MODE_MOBILE)return shell_error(shell,EINVAL);
	if(width<96||height<64||width>INT32_MAX||height>INT32_MAX)
		return shell_error(shell,ERANGE);
	shell->width=width,shell->height=height,shell->requested_mode=mode;
	shell->desktop_page_follow_active=true;
	if(mode==GUI_DESKTOP_SHELL_MODE_AUTO)
		shell->mode=width<720||height>width?GUI_DESKTOP_SHELL_MODE_MOBILE:GUI_DESKTOP_SHELL_MODE_DESKTOP;
	else shell->mode=mode;
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)
		shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
	shell_theme_apply(shell);
	if(gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_set_theme(
	gui_desktop_shell*shell,gui_desktop_shell_theme theme
){
	if(!shell||theme>GUI_DESKTOP_SHELL_THEME_HIGH_CONTRAST)
		return shell_error(shell,EINVAL);
	shell->theme_variant=theme;
	shell->desktop_page_follow_active=true;
	shell_theme_apply(shell);
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_set_desktops(
	gui_desktop_shell*shell,const uint32_t*desktops,size_t count,
	uint32_t active
){
	size_t selected=GUI_DESKTOP_SHELL_NO_INDEX;
	if(!shell||!desktops||!count)return shell_error(shell,EINVAL);
	for(size_t index=0;index<count;index++){
		for(size_t previous=0;previous<index;previous++)
			if(desktops[index]==desktops[previous])return shell_error(shell,EEXIST);
		if(desktops[index]==active)selected=index;
	}
	if(selected==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	if(shell_reserve_desktops(shell,count)<0)return -1;
	memcpy(shell->desktops,desktops,count*sizeof(desktops[0]));
	shell->desktop_count=count,shell->active_desktop=selected;
	shell->task_page=0;
	shell->desktop_page=0,shell->desktop_page_follow_active=true;
	for(size_t index=0;index<shell->task_count;index++)
		if(shell_desktop_index(shell,shell->tasks[index].desktop_id)==GUI_DESKTOP_SHELL_NO_INDEX)
			shell->tasks[index].desktop_id=active;
	if(shell->active_task<shell->task_count&&
		shell->tasks[shell->active_task].desktop_id!=active)
		shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_add_app(
	gui_desktop_shell*shell,uint32_t id,const char*name,const char*command
){
	gui_desktop_shell_app app={.id=id};
	if(!shell)return shell_error(NULL,EINVAL);
	if(!name||!name[0]||!command||!command[0])return shell_error(shell,EINVAL);
	if(shell->app_count==SIZE_MAX)return shell_error(shell,EOVERFLOW);
	for(size_t index=0;index<shell->app_count;index++)
		if(shell->apps[index].id==id)return shell_error(shell,EEXIST);
	if(!(app.name=strdup(name)))return shell_error(shell,errno?:ENOMEM);
	if(!(app.command=strdup(command))){
		int saved=errno?:ENOMEM;
		free(app.name);
		return shell_error(shell,saved);
	}
	if(shell_reserve_apps(shell,shell->app_count+1U)<0){
		int saved=errno;
		free(app.name),free(app.command),errno=saved;
		return -1;
	}
	shell->apps[shell->app_count++]=app;
	shell_filter_apps(shell,false);
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_set_launcher_query(
	gui_desktop_shell*shell,const char*query
){
	if(!shell||!query)return shell_error(shell,EINVAL);
	if(desktop_shell_search_query_set(
		&shell->launcher_query,&shell->launcher_query_length,
		&shell->launcher_query_capacity,query
	)<0)return shell_error(shell,errno);
	shell_filter_apps(shell,true);
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true,shell->last_error=0;
	return 0;
}

int gui_desktop_shell_add_task(
	gui_desktop_shell*shell,uint32_t id,uint32_t desktop_id,const char*title
){
	gui_desktop_shell_task task={
		.id=id,
		.window_id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=desktop_id,
		.owner_pid=id<=INT32_MAX?(int32_t)id:0,
	};
	if(!shell)return shell_error(NULL,EINVAL);
	if(!title||!title[0])return shell_error(shell,EINVAL);
	if(shell->task_count==SIZE_MAX)return shell_error(shell,EOVERFLOW);
	if(shell_task_index(shell,id)!=GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,EEXIST);
	if(shell_desktop_index(shell,desktop_id)==GUI_DESKTOP_SHELL_NO_INDEX)
		return shell_error(shell,ENOENT);
	if(!(task.title=strdup(title)))return shell_error(shell,errno?:ENOMEM);
	if(shell_reserve_next_task(shell)<0){
		int saved=errno;
		free(task.title),errno=saved;
		return -1;
	}
	shell->tasks[shell->task_count++]=task;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_remove_task(gui_desktop_shell*shell,uint32_t id){
	size_t index;
	if(!shell)return shell_error(NULL,EINVAL);
	index=shell_task_index(shell,id);
	return shell_remove_task_index(shell,index);
}

int gui_desktop_shell_set_active_task(gui_desktop_shell*shell,uint32_t id){
	size_t desktop,index;
	if(!shell)return shell_error(NULL,EINVAL);
	index=shell_task_index(shell,id);
	if(index==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	desktop=shell_desktop_index(shell,shell->tasks[index].desktop_id);
	if(desktop==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	shell->active_task=index;
	shell->active_desktop=desktop;
	shell->task_page_follow_active=true;
	shell->desktop_page_follow_active=true;
	shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_APP;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_update_window(
	gui_desktop_shell*shell,const struct window_ioctl_window*window
){
	gui_desktop_shell_task*task;
	char*title=NULL;
	size_t desktop,index;
	uint32_t id;
	if(!shell||!window||window->version!=WINDOW_ABI_VERSION||
		window->id==WINDOW_UAPI_ID_AUTO||!memchr(window->title,0,sizeof(window->title)))
		return shell_error(shell,EINVAL);
	desktop=shell_desktop_index(shell,window->desktop_id);
	if(desktop==GUI_DESKTOP_SHELL_NO_INDEX){
		if(shell->desktop_count==SIZE_MAX)return shell_error(shell,EOVERFLOW);
		if(shell_reserve_desktops(shell,shell->desktop_count+1U)<0)return -1;
		desktop=shell->desktop_count;
		shell->desktops[shell->desktop_count++]=window->desktop_id;
	}
	index=shell_window_index(shell,window->id);
	if(index==GUI_DESKTOP_SHELL_NO_INDEX&&window->owner_pid>0)
		for(size_t pending=0;pending<shell->task_count;pending++)if(
			shell->tasks[pending].window_id==WINDOW_UAPI_ID_AUTO&&
			shell->tasks[pending].owner_pid==window->owner_pid
		){
			index=pending;
			break;
		}
	if(index==GUI_DESKTOP_SHELL_NO_INDEX){
		if(!(title=strdup(window->title[0]?window->title:"Application")))
			return shell_error(shell,errno?:ENOMEM);
		if(shell_reserve_next_task(shell)<0){
			int saved=errno;
			free(title),errno=saved;
			return -1;
		}
		id=shell_allocate_task_id(shell,window->id);
		if(id==WINDOW_UAPI_ID_AUTO){free(title);return shell_error(shell,ENOSPC);}
		index=shell->task_count++;
		shell->tasks[index]=(gui_desktop_shell_task){.id=id};
	}else if(window->title[0]&&!(title=strdup(window->title)))
		return shell_error(shell,errno?:ENOMEM);
	else if(!window->title[0]&&!shell->tasks[index].title&&
		!(title=strdup("Application")))return shell_error(shell,errno?:ENOMEM);
	if(title){
		free(shell->tasks[index].title);
		shell->tasks[index].title=title;
	}
	task=&shell->tasks[index];
	task->window_id=window->id;
	task->desktop_id=window->desktop_id;
	task->owner_pid=window->owner_pid;
	task->scene_generation=window->generation;
	if(window->flags&WINDOW_STATE_FOCUSED){
		shell->active_task=index;
		shell->active_desktop=desktop;
		shell->task_page_follow_active=true;
		shell->desktop_page_follow_active=true;
	}else if(shell->active_task==index){
		shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
		shell->task_page=0;
		shell->task_page_follow_active=false;
		if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP)
			shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
	}
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_remove_window(gui_desktop_shell*shell,uint32_t window_id){
	size_t index;
	if(!shell)return shell_error(NULL,EINVAL);
	index=shell_window_index(shell,window_id);
	if(index==GUI_DESKTOP_SHELL_NO_INDEX)return 0;
	return shell_remove_task_index(shell,index);
}

size_t gui_desktop_shell_remove_owner(gui_desktop_shell*shell,int32_t owner_pid){
	size_t removed=0;
	if(!shell||owner_pid<=0){
		if(shell)shell->last_error=EINVAL;
		errno=EINVAL;
		return 0;
	}
	for(size_t index=0;index<shell->task_count;){
		if(shell->tasks[index].owner_pid!=owner_pid||
			shell->tasks[index].window_id!=WINDOW_UAPI_ID_AUTO){index++;continue;}
		if(shell_remove_task_index(shell,index)<0)break;
		removed++;
	}
	return removed;
}

int gui_desktop_shell_set_active_window(
	gui_desktop_shell*shell,uint32_t window_id
){
	size_t desktop,index;
	if(!shell)return shell_error(NULL,EINVAL);
	index=shell_window_index(shell,window_id);
	if(index==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	desktop=shell_desktop_index(shell,shell->tasks[index].desktop_id);
	if(desktop==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	shell->active_task=index,shell->active_desktop=desktop;
	shell->task_page_follow_active=true;
	shell->desktop_page_follow_active=true;
	shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_APP;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_clear_active_window(
	gui_desktop_shell*shell,uint32_t window_id
){
	bool changed=false;
	if(!shell)return shell_error(NULL,EINVAL);
	if(shell->active_task<shell->task_count){
		if(window_id!=WINDOW_UAPI_ID_AUTO&&
			shell->tasks[shell->active_task].window_id!=window_id)return 0;
		shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
		changed=true;
	}else if(window_id!=WINDOW_UAPI_ID_AUTO)return 0;
	if(shell->task_page||shell->task_page_follow_active)changed=true;
	shell->task_page=0,shell->task_page_follow_active=false;
	if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP){
		shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
		changed=true;
	}
	if(!changed)return 0;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_update_clock(gui_desktop_shell*shell,const char*text){
	char clock[GUI_DESKTOP_SHELL_CLOCK_MAX];
	if(!shell)return shell_error(NULL,EINVAL);
	if(shell_copy_text(clock,sizeof(clock),text)<0)return shell_error(shell,errno);
	if(!strcmp(shell->clock,clock))return 0;
	memcpy(shell->clock,clock,sizeof(clock));
	shell->dirty=true;
	return 1;
}

int gui_desktop_shell_tick(gui_desktop_shell*shell){
	char clock[GUI_DESKTOP_SHELL_CLOCK_MAX];
	int result;
	if(!shell)return shell_error(NULL,EINVAL);
	if(!shell->backend||!shell->backend->clock_text)return 0;
	if((result=shell->backend->clock_text(shell->backend_opaque,clock,sizeof(clock)))<0)
		return shell_error(shell,errno?:EIO);
	return gui_desktop_shell_update_clock(shell,clock);
}

void gui_desktop_shell_request_exit(gui_desktop_shell*shell){
	if(!shell)return;
	shell->running=false;
}

static int shell_switch_desktop(gui_desktop_shell*shell,size_t index){
	uint32_t id;
	if(index>=shell->desktop_count)return shell_error(shell,EINVAL);
	id=shell->desktops[index];
	if(shell->backend&&shell->backend->activate_desktop)
		if(shell->backend->activate_desktop(shell->backend_opaque,id)<0)
			return shell_error(shell,errno?:EIO);
	shell->active_desktop=index;
	shell->task_page=0;
	shell->desktop_page_follow_active=true;
	if(shell->active_task<shell->task_count&&shell->tasks[shell->active_task].desktop_id!=id)
		shell->active_task=GUI_DESKTOP_SHELL_NO_INDEX;
	shell->launcher_open=false;
	shell_reset_launcher(shell);
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_launch_app(gui_desktop_shell*shell,size_t index){
	uint32_t owner_id,task_id;
	int r;
	if(index>=shell->app_count)return shell_error(shell,EINVAL);
	if(!shell->backend||!shell->backend->launch)return shell_error(shell,ENOSYS);
	if(shell_reserve_next_task(shell)<0)return -1;
	if(shell->backend->launch(shell->backend_opaque,&shell->apps[index],&owner_id)<0)
		return shell_error(shell,errno?:EIO);
	task_id=shell_allocate_task_id(shell,owner_id);
	if(task_id==WINDOW_UAPI_ID_AUTO){
		shell_stop_launched_task(shell,owner_id);
		return shell_error(shell,ENOSPC);
	}
	r=gui_desktop_shell_add_task(
		shell,task_id,shell->desktops[shell->active_desktop],shell->apps[index].name
	);
	if(r<0){
		shell_stop_launched_task(shell,owner_id);
		return r;
	}
	shell->tasks[shell->task_count-1].owner_pid=owner_id<=INT32_MAX?(int32_t)owner_id:0;
	shell->active_task=shell->task_count-1;
	shell->task_page_follow_active=true;
	shell->launcher_open=false;
	shell_reset_launcher(shell);
	shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_APP;
	if(gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_activate_task(gui_desktop_shell*shell,size_t index){
	gui_desktop_shell_task*task;
	size_t desktop;
	if(index>=shell->task_count)return shell_error(shell,EINVAL);
	task=&shell->tasks[index];
	if(task->close_requested)return shell_error(shell,EBUSY);
	desktop=shell_desktop_index(shell,task->desktop_id);
	if(desktop==GUI_DESKTOP_SHELL_NO_INDEX)return shell_error(shell,ENOENT);
	if(desktop!=shell->active_desktop&&shell_switch_desktop(shell,desktop)<0)return -1;
	if(shell->backend&&shell->backend->activate_task)
		if(shell->backend->activate_task(shell->backend_opaque,task)<0)
			return shell_error(shell,errno?:EIO);
	shell->active_task=index;
	shell->task_page_follow_active=true;
	shell->launcher_open=false;
	shell_reset_launcher(shell);
	shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_APP;
	if(gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_close_task(gui_desktop_shell*shell,size_t index){
	gui_desktop_shell_task*task;
	if(!shell)return shell_error(NULL,EINVAL);
	if(index>=shell->task_count)return shell_error(shell,ENOENT);
	task=&shell->tasks[index];
	if(task->close_requested)return shell_error(shell,EALREADY);
	if(!shell->backend||!shell->backend->close_task)return shell_error(shell,ENOSYS);
	if(shell->backend->close_task(shell->backend_opaque,task)<0)
		return shell_error(shell,errno?:EIO);
	task->close_requested=true;
	shell->dirty=true,shell->last_error=0;
	return 0;
}

static int shell_page_tasks(gui_desktop_shell*shell,int direction){
	if(shell->task_page_count<=1)return 0;
	shell->task_page_follow_active=false;
	if(direction<0){
		if(shell->task_page)shell->task_page--;
	}else if(shell->task_page+1<shell->task_page_count)shell->task_page++;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_page_launcher(gui_desktop_shell*shell,int direction){
	size_t page,offset=0,selection;
	if(shell->launcher_page_count<=1||!shell->launcher_page_size||
		!shell->launcher_match_count)return 0;
	page=shell->launcher_page;
	if(shell->launcher_selection<shell->launcher_match_count&&
		shell->launcher_selection/shell->launcher_page_size==page)
		offset=shell->launcher_selection%shell->launcher_page_size;
	if(direction<0){
		if(!page)return 0;
		page--;
	}else{
		if(page+1U>=shell->launcher_page_count)return 0;
		page++;
	}
	selection=page*shell->launcher_page_size+offset;
	if(selection>=shell->launcher_match_count)selection=shell->launcher_match_count-1U;
	shell->launcher_page=page,shell->launcher_selection=selection;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

static int shell_page_desktops(gui_desktop_shell*shell,int direction){
	if(shell->desktop_page_count<=1)return 0;
	shell->desktop_page_follow_active=false;
	if(direction<0){
		if(shell->desktop_page)shell->desktop_page--;
	}else if(shell->desktop_page+1<shell->desktop_page_count)shell->desktop_page++;
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}

int gui_desktop_shell_activate(
	gui_desktop_shell*shell,gui_desktop_shell_hit hit
){
	if(!shell)return shell_error(NULL,EINVAL);
	switch(hit.kind){
	case GUI_DESKTOP_SHELL_HIT_NONE:return 0;
	case GUI_DESKTOP_SHELL_HIT_LAUNCHER:
		shell->launcher_open=!shell->launcher_open;
		shell_reset_launcher(shell);
		break;
	case GUI_DESKTOP_SHELL_HIT_APP:return shell_launch_app(shell,hit.index);
	case GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS:return shell_page_launcher(shell,-1);
	case GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT:return shell_page_launcher(shell,1);
	case GUI_DESKTOP_SHELL_HIT_TASK:return shell_activate_task(shell,hit.index);
	case GUI_DESKTOP_SHELL_HIT_TASK_CLOSE:return gui_desktop_shell_close_task(shell,hit.index);
	case GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS:return shell_page_tasks(shell,-1);
	case GUI_DESKTOP_SHELL_HIT_TASK_NEXT:return shell_page_tasks(shell,1);
	case GUI_DESKTOP_SHELL_HIT_DESKTOP:return shell_switch_desktop(shell,hit.index);
	case GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS:return shell_page_desktops(shell,-1);
	case GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT:return shell_page_desktops(shell,1);
	case GUI_DESKTOP_SHELL_HIT_NAV_BACK:
		if(shell->launcher_open)shell->launcher_open=false,shell_reset_launcher(shell);
		else if(shell->mobile_view!=GUI_DESKTOP_SHELL_MOBILE_HOME)
			shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
		break;
	case GUI_DESKTOP_SHELL_HIT_NAV_HOME:
		shell->launcher_open=false;
		shell_reset_launcher(shell);
		shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_HOME;
		break;
	case GUI_DESKTOP_SHELL_HIT_NAV_TASKS:
		shell->launcher_open=false;
		shell_reset_launcher(shell);
		shell->mobile_view=GUI_DESKTOP_SHELL_MOBILE_TASKS;
		shell->task_page_follow_active=shell->active_task<shell->task_count;
		break;
	default:return shell_error(shell,EINVAL);
	}
	if(shell->width&&gui_desktop_shell_layout_update(shell)<0)return -1;
	shell->dirty=true;
	return 0;
}
