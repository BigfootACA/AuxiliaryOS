/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/wait.h>

static gui_pixel_format desktop_shell_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int desktop_shell_backend_launch(
	void*opaque,const gui_desktop_shell_app*app,uint32_t*task_id
){
	char*const arguments[]={"/bin/sh","-c",(char*)app->command,NULL};
	pid_t child;
	(void)opaque;
	if(!app||!task_id){errno=EINVAL;return -1;}
	child=fork();
	if(child<0)return -1;
	if(!child){
		execv(arguments[0],arguments);
		_exit(127);
	}
	*task_id=(uint32_t)child;
	return 0;
}

static int desktop_shell_backend_activate_task(
	void*opaque,const gui_desktop_shell_task*task
){
	desktop_shell_display*display=opaque;
	if(!display||!task){errno=EINVAL;return -1;}
	if(task->window_id!=WINDOW_UAPI_ID_AUTO){
		if(!display->manager){errno=EPERM;return -1;}
		if(gui_window_client_manager_set_visible(
			&display->client,task->window_id,true,++display->cookie
		)<0)return -1;
		return gui_window_client_manager_activate(
			&display->client,task->window_id,true,++display->cookie
		);
	}
	if(task->owner_pid>0)return kill((pid_t)task->owner_pid,SIGCONT);
	errno=ENOENT;
	return -1;
}

static int desktop_shell_backend_close_task(
	void*opaque,const gui_desktop_shell_task*task
){
	desktop_shell_display*display=opaque;
	if(!display||!task){errno=EINVAL;return -1;}
	if(task->window_id==WINDOW_UAPI_ID_AUTO){
		if(task->owner_pid<=0){errno=ENOENT;return -1;}
		if(kill((pid_t)task->owner_pid,SIGTERM)<0&&errno!=ESRCH)return -1;
		return 0;
	}
	if(!display->manager){errno=EPERM;return -1;}
	return gui_window_client_manager_close_window(&display->client,task->window_id);
}

static int desktop_shell_backend_activate_desktop(void*opaque,uint32_t id){
	desktop_shell_display*display=opaque;
	if(gui_window_client_set_desktop(&display->client,id)<0)return -1;
	return gui_window_client_desktop_activate(&display->client,id);
}

static int desktop_shell_backend_present(void*opaque,const gui_rect*damage){
	desktop_shell_display*display=opaque;
	uint64_t cookie=++display->cookie;
	if(gui_window_client_damage(&display->client,damage,cookie)<0)return -1;
	return gui_window_client_present(&display->client,false,cookie,NULL);
}

static int desktop_shell_backend_clock(void*opaque,char*buffer,size_t length){
	struct timespec now;
	struct tm local;
	(void)opaque;
	if(!buffer||!length){errno=EINVAL;return -1;}
	if(clock_gettime(CLOCK_REALTIME,&now)<0||!localtime_r(&now.tv_sec,&local))return -1;
	if(!strftime(buffer,length,"%H:%M:%S",&local)){errno=ENOSPC;return -1;}
	return 0;
}

static const gui_desktop_shell_backend desktop_shell_backend={
	.launch=desktop_shell_backend_launch,
	.activate_task=desktop_shell_backend_activate_task,
	.close_task=desktop_shell_backend_close_task,
	.activate_desktop=desktop_shell_backend_activate_desktop,
	.present=desktop_shell_backend_present,
	.clock_text=desktop_shell_backend_clock,
};

static int desktop_shell_display_canvas(desktop_shell_display*display){
	struct window_ioctl_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&display->client,&info)<0)return -1;
	format=desktop_shell_canvas_format(info.format);
	if((int)format<0){errno=ENOTSUP;return -1;}
	if(info.buffer_size>SIZE_MAX||info.stride>SIZE_MAX){errno=EOVERFLOW;return -1;}
	return gui_canvas_init(
		&display->canvas,gui_window_client_pixels(&display->client),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	);
}

static bool desktop_shell_append_desktop(
	uint32_t*ids,size_t*count,uint32_t id
){
	for(size_t index=0;index<*count;index++)if(ids[index]==id)return false;
	if(*count>=GUI_DESKTOP_SHELL_MAX_DESKTOPS)return false;
	ids[(*count)++]=id;
	return true;
}

static int desktop_shell_display_desktops(desktop_shell_display*display){
	struct window_ioctl_desktop active={0},desktop;
	uint32_t ids[GUI_DESKTOP_SHELL_MAX_DESKTOPS];
	uint32_t active_id=WINDOW_UAPI_DESKTOP_DEFAULT;
	size_t count=0;
	if(!(display->client.caps.features&WINDOW_FEATURE_DESKTOPS)){
		ids[count++]=WINDOW_UAPI_DESKTOP_DEFAULT;
		return gui_desktop_shell_set_desktops(&display->shell,ids,count,ids[0]);
	}
	if(gui_window_client_desktop_get(
		&display->client,WINDOW_UAPI_DESKTOP_ACTIVE,&active
	)==0)active_id=active.id;
	(void)desktop_shell_append_desktop(ids,&count,active_id);
	if(gui_window_client_desktop_get(
		&display->client,WINDOW_UAPI_DESKTOP_DEFAULT,&desktop
	)==0)(void)desktop_shell_append_desktop(ids,&count,desktop.id);
	for(uint32_t requested=1;requested<GUI_DESKTOP_SHELL_MAX_DESKTOPS;requested++){
		if(gui_window_client_desktop_create(&display->client,requested,&desktop)==0||
			(errno==EEXIST&&gui_window_client_desktop_get(
				&display->client,requested,&desktop
			)==0))
			(void)desktop_shell_append_desktop(ids,&count,desktop.id);
	}
	return gui_desktop_shell_set_desktops(&display->shell,ids,count,active_id);
}

static int desktop_shell_display_default_apps(desktop_shell_display*display){
	static const struct{
		uint32_t id;
		const char*name;
		const char*program;
	}apps[]={
		{1,"Terminal","/bin/terminal"},
		{2,"Files","/bin/file-manager"},
		{3,"Settings","/bin/settings"},
		{4,"System Monitor","/bin/system-monitor"},
		{5,"Text Editor","/bin/text-editor"},
		{6,"Calculator","/bin/calculator"},
		{7,"Image Viewer","/bin/image-viewer"},
	};
	for(size_t index=0;index<sizeof(apps)/sizeof(apps[0]);index++){
		char command[GUI_DESKTOP_SHELL_COMMAND_MAX];
		int length=snprintf(
			command,sizeof(command),"%s --display %u",
			apps[index].program,display->output
		);
		if(length<0||(size_t)length>=sizeof(command)){errno=EOVERFLOW;return -1;}
		if(gui_desktop_shell_add_app(
			&display->shell,apps[index].id,apps[index].name,command
		)<0)return -1;
	}
	return 0;
}

static bool desktop_shell_manager_window(
	const desktop_shell_display*display,const struct window_ioctl_window*window
){
	return (window->flags&WINDOW_STATE_MANAGER)||window->id==display->window_id;
}

int desktop_shell_display_sync_windows(desktop_shell_display*display){
	struct window_ioctl_manager before,after;
	struct window_ioctl_window window;
	if(!display||!display->manager){errno=EPERM;return -1;}
	for(unsigned attempt=0;attempt<8;attempt++){
		if(gui_window_client_manager_status(&display->client,&before)<0)return -1;
		for(uint32_t index=0;index<before.window_count;index++){
			if(gui_window_client_manager_window(
				&display->client,0,index,0,before.generation,&window
			)<0){
				if(errno==EAGAIN||errno==ENOENT)goto retry;
				return -1;
			}
			if(!desktop_shell_manager_window(display,&window)&&
				gui_desktop_shell_update_window(&display->shell,&window)<0)return -1;
		}
		if(gui_window_client_manager_status(&display->client,&after)<0)return -1;
		if(after.generation!=before.generation||after.window_count!=before.window_count)goto retry;
		for(size_t index=0;index<display->shell.task_count;){
			gui_desktop_shell_task*task=&display->shell.tasks[index];
			if(task->window_id==WINDOW_UAPI_ID_AUTO||task->scene_generation==after.generation){
				index++;
				continue;
			}
			if(gui_desktop_shell_remove_window(&display->shell,task->window_id)<0&&
				errno!=ENOENT)return -1;
		}
		display->manager_generation=after.generation;
		if(after.focused_id!=WINDOW_UAPI_ID_AUTO&&after.focused_id!=display->window_id)
			(void)gui_desktop_shell_set_active_window(&display->shell,after.focused_id);
		else (void)gui_desktop_shell_clear_active_window(
			&display->shell,WINDOW_UAPI_ID_AUTO
		);
		return 0;
retry:
		continue;
	}
	errno=EAGAIN;
	return -1;
}

static int desktop_shell_display_manager_event(
	desktop_shell_display*display,const struct window_event*event
){
	struct window_ioctl_window window;
	uint64_t generation=event->manager.generation;
	if(!generation||generation<=display->manager_generation)return 0;
	if((event->flags&WINDOW_EVENT_OVERFLOW)||
		generation!=display->manager_generation+1||event->window_id==WINDOW_UAPI_ID_AUTO)
		return desktop_shell_display_sync_windows(display);
	if(event->type==WINDOW_EVENT_MANAGER_REMOVED){
		if(gui_desktop_shell_remove_window(&display->shell,event->window_id)<0&&
			errno!=ENOENT)return -1;
		display->manager_generation=generation;
		return 0;
	}
	if(gui_window_client_manager_window(
		&display->client,WINDOW_QUERY_BY_ID,0,event->window_id,generation,&window
	)<0){
		if(errno==EAGAIN||errno==ENOENT)return desktop_shell_display_sync_windows(display);
		return -1;
	}
	if(!desktop_shell_manager_window(display,&window)&&
		gui_desktop_shell_update_window(&display->shell,&window)<0)return -1;
	display->manager_generation=generation;
	return 0;
}

int desktop_shell_display_open(
	desktop_shell_display*display,unsigned output,
	gui_desktop_shell_mode mode,gui_desktop_shell_theme theme
){
	gui_window_create_options options;
	struct window_ioctl_manager manager;
	uint32_t format;
	int saved;
	if(!display){errno=EINVAL;return -1;}
	memset(display,0,sizeof(*display));
	display->output=output;
	gui_window_client_init(&display->client);
	gui_desktop_shell_init(&display->shell);
	if(desktop_shell_accessibility_init(&display->accessibility)<0){
		desktop_shell_accessibility_destroy(&display->accessibility);
		return -1;
	}
	if(gui_window_client_open(&display->client,output,true)<0)goto fail;
	if((display->client.caps.features&(WINDOW_FEATURE_MANAGER|WINDOW_FEATURE_MMAP|
		WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MANAGER|WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		 WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT)){errno=ENOTSUP;goto fail;}
	if(gui_window_client_manager_claim(&display->client,&manager)<0)goto fail;
	display->manager=true,display->manager_generation=manager.generation;
	if(display->client.caps.features&WINDOW_FEATURE_TITLE)
		if(gui_window_client_set_title(&display->client,"Desktop Shell")<0)goto fail;
	format=display->client.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(display->client.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;goto fail;}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=display->client.caps.width,
		.height=display->client.caps.height,
		.format=format,
		.opacity=UINT8_MAX,
		.cookie=++display->cookie,
	};
	if(gui_window_client_create(&display->client,&options,&display->window_id)<0||
		gui_window_client_map(&display->client)<0||desktop_shell_display_canvas(display)<0)
		goto fail;
	if(gui_desktop_shell_set_backend(
		&display->shell,&desktop_shell_backend,display
	)<0||gui_desktop_shell_configure(
		&display->shell,display->canvas.width,display->canvas.height,mode
	)<0||gui_desktop_shell_set_theme(&display->shell,theme)<0||
			desktop_shell_display_desktops(display)<0||
			desktop_shell_display_default_apps(display)<0||
			desktop_shell_display_sync_windows(display)<0||
			gui_desktop_shell_tick(&display->shell)<0)
		goto fail;
	gui_desktop_shell_input_init(
		&display->input,display->canvas.width,display->canvas.height
	);
	display->active=true;
	if(desktop_shell_display_flush(display)<0)goto fail;
	if(display->client.caps.features&WINDOW_FEATURE_RESTACK)
		if(gui_window_client_restack(
			&display->client,WINDOW_RESTACK_LOWER,++display->cookie
		)<0)goto fail;
	return 0;
fail:
	saved=errno;
	desktop_shell_display_close(display);
	errno=saved;
	return -1;
}

void desktop_shell_display_close(desktop_shell_display*display){
	if(!display)return;
	if(display->client.created)(void)gui_window_client_destroy(&display->client);
	if(display->manager)(void)gui_window_client_manager_release(&display->client);
	(void)gui_window_client_close(&display->client);
	desktop_shell_accessibility_destroy(&display->accessibility);
	gui_desktop_shell_destroy(&display->shell);
	display->manager=false,display->active=false;
}

static int desktop_shell_display_reconfigure(desktop_shell_display*display){
	struct window_ioctl_info info;
	bool remap;
	if(gui_window_client_get_info(&display->client,&info)<0)return -1;
	remap=gui_window_client_mapping_size(&display->client)!=(size_t)info.map_size;
	if(remap&&gui_window_client_remap(&display->client)<0)return -1;
	if(desktop_shell_display_canvas(display)<0)return -1;
	return gui_desktop_shell_configure(
		&display->shell,display->canvas.width,display->canvas.height,
		display->shell.requested_mode
	);
}

static int64_t desktop_shell_add_coordinate(int64_t first,int64_t second){
	if(second>0&&first>INT64_MAX-second)return INT64_MAX;
	if(second<0&&first<INT64_MIN-second)return INT64_MIN;
	return first+second;
}

static int64_t desktop_shell_pointer_delta(int64_t current,int64_t start){
	if(start<0&&current>INT64_MAX+start)return INT64_MAX;
	if(start>0&&current<INT64_MIN+start)return INT64_MIN;
	return current-start;
}

static uint32_t desktop_shell_resize_extent(uint32_t start,int64_t delta,bool increase,uint32_t minimum){
	__int128 value=(__int128)start+(increase?delta:-(__int128)delta);
	if(value<minimum)return minimum;
	if(value>UINT32_MAX)return UINT32_MAX;
	return (uint32_t)value;
}

static int desktop_shell_drag_start(
	desktop_shell_display*display,const struct window_event*event
){
	struct window_ioctl_window window;
	uint32_t region=event->input.region;
	if(display->drag.kind!=DESKTOP_SHELL_DRAG_NONE||
		!(event->flags&WINDOW_EVENT_HAS_TARGET)||event->window_id==display->window_id)return 0;
	if(gui_window_client_manager_activate(
		&display->client,event->window_id,false,++display->cookie
	)<0)return -1;
	(void)gui_desktop_shell_set_active_window(&display->shell,event->window_id);
	if(!(region&(WINDOW_INPUT_REGION_BORDER_LEFT|WINDOW_INPUT_REGION_BORDER_RIGHT|
		WINDOW_INPUT_REGION_BORDER_TOP|WINDOW_INPUT_REGION_BORDER_BOTTOM)))return 0;
	if(gui_window_client_manager_window(
		&display->client,WINDOW_QUERY_BY_ID,0,event->window_id,0,&window
	)<0)return -1;
	display->drag=(desktop_shell_drag){
		.kind=region==WINDOW_INPUT_REGION_BORDER_TOP?
			DESKTOP_SHELL_DRAG_MOVE:DESKTOP_SHELL_DRAG_RESIZE,
		.window_id=event->window_id,
		.region=region,
		.slot=event->input.slot,
		.pointer_x=event->input.global_x,
		.pointer_y=event->input.global_y,
		.x=window.x,
		.y=window.y,
		.width=window.width,
		.height=window.height,
	};
	return 0;
}

static int desktop_shell_drag_update(
	desktop_shell_display*display,const struct window_event*event
){
	desktop_shell_drag*drag=&display->drag;
	int64_t delta_x,delta_y,x,y;
	uint32_t width,height;
	if(drag->kind==DESKTOP_SHELL_DRAG_NONE||event->window_id!=drag->window_id)return 0;
	delta_x=desktop_shell_pointer_delta(event->input.global_x,drag->pointer_x);
	delta_y=desktop_shell_pointer_delta(event->input.global_y,drag->pointer_y);
	if(drag->kind==DESKTOP_SHELL_DRAG_MOVE)
		return gui_window_client_manager_move(
			&display->client,drag->window_id,
			desktop_shell_add_coordinate(drag->x,delta_x),
			desktop_shell_add_coordinate(drag->y,delta_y),++display->cookie
		);
	x=drag->x,y=drag->y,width=drag->width,height=drag->height;
	if(drag->region&WINDOW_INPUT_REGION_BORDER_LEFT){
		width=desktop_shell_resize_extent(drag->width,delta_x,false,96);
		x=desktop_shell_add_coordinate(drag->x,(int64_t)drag->width-width);
	}else if(drag->region&WINDOW_INPUT_REGION_BORDER_RIGHT)
		width=desktop_shell_resize_extent(drag->width,delta_x,true,96);
	if(drag->region&WINDOW_INPUT_REGION_BORDER_TOP){
		height=desktop_shell_resize_extent(drag->height,delta_y,false,64);
		y=desktop_shell_add_coordinate(drag->y,(int64_t)drag->height-height);
	}else if(drag->region&WINDOW_INPUT_REGION_BORDER_BOTTOM)
		height=desktop_shell_resize_extent(drag->height,delta_y,true,64);
	if(width!=drag->width||height!=drag->height)
		if(gui_window_client_manager_resize(
			&display->client,drag->window_id,width,height,++display->cookie
		)<0)return -1;
	if(x!=drag->x||y!=drag->y)
		return gui_window_client_manager_move(
			&display->client,drag->window_id,x,y,++display->cookie
		);
	return 0;
}

static int desktop_shell_display_global_input(
	desktop_shell_display*display,const struct window_event*event
){
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		gui_desktop_shell_global_reset(&display->shell);
		display->drag.kind=DESKTOP_SHELL_DRAG_NONE;
	}
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		if(!(event->flags&WINDOW_EVENT_HAS_TARGET)||event->window_id==display->window_id)
			return gui_desktop_shell_clear_active_window(
				&display->shell,WINDOW_UAPI_ID_AUTO
			);
		if(gui_desktop_shell_set_active_window(&display->shell,event->window_id)<0&&errno!=ENOENT)
			return -1;
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
		return gui_desktop_shell_clear_active_window(&display->shell,event->window_id);
	case WINDOW_EVENT_KEYBOARD_KEY:
		return gui_desktop_shell_global_key(
			&display->shell,event->input.input_code,event->input.input_value
		);
	case WINDOW_EVENT_KEYBOARD_RESET:
		gui_desktop_shell_global_reset(&display->shell);
		return 0;
	case WINDOW_EVENT_POINTER_BUTTON:
		if(event->input.input_code!=BTN_LEFT)return 0;
		if(event->input.input_value)return desktop_shell_drag_start(display,event);
		display->drag.kind=DESKTOP_SHELL_DRAG_NONE;
		return 0;
	case WINDOW_EVENT_POINTER_MOTION:return desktop_shell_drag_update(display,event);
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_POINTER_LEAVE:display->drag.kind=DESKTOP_SHELL_DRAG_NONE;return 0;
	case WINDOW_EVENT_TOUCH_DOWN:return desktop_shell_drag_start(display,event);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(display->drag.kind!=DESKTOP_SHELL_DRAG_NONE&&display->drag.slot!=event->input.slot)
			return 0;
		return desktop_shell_drag_update(display,event);
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(display->drag.kind!=DESKTOP_SHELL_DRAG_NONE&&display->drag.slot==event->input.slot)
			display->drag.kind=DESKTOP_SHELL_DRAG_NONE;
		return 0;
	default:return 0;
	}
}

int desktop_shell_display_events(desktop_shell_display*display){
	struct window_event event;
	int count=0,result;
	if(!display||!display->active){errno=EINVAL;return -1;}
	while((result=gui_window_client_next_event(&display->client,&event))>0){
		count++;
		if(event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION){
			if(desktop_shell_accessibility_handle_event(
				&display->accessibility,&display->shell,&event
			)<0)display->shell.last_error=errno;
			continue;
		}
		if(event.type==WINDOW_EVENT_MANAGER_ADDED||event.type==WINDOW_EVENT_MANAGER_REMOVED||
			event.type==WINDOW_EVENT_MANAGER_CHANGED){
			if(desktop_shell_display_manager_event(display,&event)<0)
				display->shell.last_error=errno;
			continue;
		}
		if(event.flags&WINDOW_EVENT_GLOBAL){
			if(desktop_shell_display_global_input(display,&event)<0)
				display->shell.last_error=errno;
			continue;
		}
		if(event.type==WINDOW_EVENT_KEYBOARD_FOCUS_IN&&event.window_id==display->window_id)
			(void)gui_desktop_shell_clear_active_window(
				&display->shell,WINDOW_UAPI_ID_AUTO
			);
		if(event.type==WINDOW_EVENT_CONFIGURE&&desktop_shell_display_reconfigure(display)<0)
			return -1;
		if(gui_desktop_shell_handle_window_event(
			&display->shell,&display->input,&event
		)<0)display->shell.last_error=errno;
		if(event.type==WINDOW_EVENT_DESTROYED){
			display->active=false;
			errno=EPIPE;
			return -1;
		}
	}
	if(result<0)return -1;
	return count;
}

int desktop_shell_display_flush(desktop_shell_display*display){
	bool accessibility_update;
	if(!display||!display->active){errno=EINVAL;return -1;}
	accessibility_update=display->shell.dirty||display->accessibility.dirty||
		!display->accessibility.published;
	if(accessibility_update&&desktop_shell_accessibility_publish(
		&display->accessibility,&display->shell,&display->client
	)<0)return -1;
	return gui_desktop_shell_flush(&display->shell,&display->canvas);
}

int desktop_shell_input_open(
	desktop_shell_input_device*input,const char*path,
	uint32_t width,uint32_t height
){
	struct input_absinfo x,y;
	if(!input||!path||!path[0]){errno=EINVAL;return -1;}
	memset(input,0,sizeof(*input));
	input->fd=-1;
	if((input->fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC))<0)return -1;
	gui_desktop_shell_input_init(&input->state,width,height);
	if(ioctl(input->fd,EVIOCGABS(ABS_X),&x)==0&&ioctl(input->fd,EVIOCGABS(ABS_Y),&y)==0)
		(void)gui_desktop_shell_input_set_absolute(
			&input->state,x.minimum,x.maximum,y.minimum,y.maximum
		);
	else if(ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_X),&x)==0&&
		ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_Y),&y)==0)
		(void)gui_desktop_shell_input_set_absolute(
			&input->state,x.minimum,x.maximum,y.minimum,y.maximum
		);
	input->active=true;
	return 0;
}

void desktop_shell_input_close(desktop_shell_input_device*input){
	if(!input)return;
	if(input->fd>=0)(void)close(input->fd);
	input->fd=-1,input->active=false,input->partial_size=0;
}

int desktop_shell_input_events(
	desktop_shell_input_device*input,gui_desktop_shell*shell
){
	int count=0;
	if(!input||!shell||!input->active){errno=EINVAL;return -1;}
	for(;;){
		struct input_event event;
		size_t remaining=sizeof(struct input_event)-input->partial_size;
		ssize_t length=read(input->fd,input->partial+input->partial_size,remaining);
		if(length<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return count;
			return -1;
		}
		if(!length){errno=EPIPE;return -1;}
		if((size_t)length>remaining){errno=EPROTO;return -1;}
		input->partial_size+=(size_t)length;
		if(input->partial_size<sizeof(struct input_event))continue;
		memcpy(&event,input->partial,sizeof(event));
		if(gui_desktop_shell_handle_evdev(
			shell,&input->state,&event
		)<0)shell->last_error=errno;
		input->partial_size=0,count++;
	}
}

void desktop_shell_reap(
	desktop_shell_display*displays,size_t display_count
){
	pid_t child;
	while((child=waitpid(-1,NULL,WNOHANG))>0)
		for(size_t index=0;index<display_count;index++)if(displays[index].active){
			int saved=errno;
			(void)gui_desktop_shell_remove_owner(&displays[index].shell,(int32_t)child);
			errno=saved;
		}
}
