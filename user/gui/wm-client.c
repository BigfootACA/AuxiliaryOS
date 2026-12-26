/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/wm-client.h>
#include<gui/bus.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<unistd.h>
#include<sys/mman.h>

/* The manager answers what it knows between two of its frames; a caller that waits longer would stall its own. */
#define WM_CLIENT_TIMEOUT_MS 250
/*
 * Changing a window waits for the compositor, retrying while it is busy
 * composing, which a software one may be for a few frames in a row.
 */
#define WM_CLIENT_ACTION_TIMEOUT_MS 10000
/* The shell asks again for a lock that was not answered, and its lock screen has to work meanwhile. */
#define WM_CLIENT_LOCK_TIMEOUT_MS 2000
/* Composing a whole output again in software takes far longer than any other request. */
#define WM_CLIENT_SCREENSHOT_TIMEOUT_MS 10000

static gui_wm_client_send_key_test_hook send_key_test_hook;
static void*send_key_test_opaque;
static gui_wm_client_send_input_test_hook send_input_test_hook;
static gui_wm_client_touchpad_route_test_hook touchpad_route_test_hook;
static void*touchpad_test_opaque;

/*
 * Calls name with what writer holds, or with nothing for NULL, which it
 * finishes with: the answer stays in result unless it fails.
 */
static int wm_call(
	const char*path,const char*name,ipcbus_writer*writer,ipcbus_result*result,int timeout_ms
){
	ipcbus_result none={0};
	int bus,called;
	if(!result)result=&none;
	if(writer&&writer->error){
		errno=writer->error;
		ipcbus_writer_fini(writer);
		return -1;
	}
	if((bus=gui_bus())<0){
		if(writer)ipcbus_writer_fini(writer);
		return -1;
	}
	result->timeout_ms=timeout_ms;
	called=writer?
		ipcbus_call_method_writer(bus,path?:WM_BUS_PATH,name,writer,result):
		ipcbus_call_method(bus,path?:WM_BUS_PATH,name,NULL,result);
	if(writer)ipcbus_writer_fini(writer);
	if(called<0)return -1;
	if(result->status<0){
		errno=-result->status;
		ipcbus_result_release(bus,result);
		return -1;
	}
	if(result==&none)ipcbus_result_release(bus,&none);
	return 0;
}

int gui_wm_client_path(unsigned output,char*path,size_t length){
	int written;
	if(!path||!length){errno=EINVAL;return -1;}
	written=snprintf(path,length,WM_BUS_PREFIX "%u",output);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void wm_release(ipcbus_result*result){
	ipcbus_result_release(gui_bus_current(),result);
}

/* A call naming an owned id or a captured {id,birth} selection. */
static int wm_call_target(const char*path,const char*name,uint32_t window_id,uint64_t birth,ipcbus_result*result){
	ipcbus_writer writer;
	if(birth>INT64_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	if(birth){
		ipcbus_write_key(&writer,"birth");
		ipcbus_write_int(&writer,(int64_t)birth);
	}
	ipcbus_write_map_end(&writer);
	return wm_call(path,name,&writer,result,WM_CLIENT_ACTION_TIMEOUT_MS);
}

static int wm_call_window(const char*path,const char*name,uint32_t id,ipcbus_result*result){
	return wm_call_target(path,name,id,0,result);
}

static bool wm_number(ipcbus_view map,const char*key,int64_t minimum,int64_t maximum,int64_t*value){
	return ipcbus_view_int(ipcbus_view_get(map,key),value)&&*value>=minimum&&*value<=maximum;
}

static bool wm_flag(ipcbus_view map,const char*key,bool*value){
	return ipcbus_view_bool(ipcbus_view_get(map,key),value);
}

static int wm_scene_task_read(ipcbus_view item,uint32_t desktop,int64_t active,int64_t active_birth,struct wm_window_info*info){
	ipcbus_view ref=ipcbus_view_get(item,"ref"),rect=ipcbus_view_get(item,"rect");
	int64_t id,birth,x,y,width,height,pid,frame,layouts;
	bool visible,stopped;
	const char*title,*placement,*application;
	size_t length;
	if(!wm_number(ref,"id",1,UINT32_MAX,&id)||!wm_number(ref,"birth",1,INT64_MAX,&birth)||
		!wm_number(rect,"x",INT32_MIN,INT32_MAX,&x)||!wm_number(rect,"y",INT32_MIN,INT32_MAX,&y)||
		!wm_number(rect,"width",1,UINT32_MAX,&width)||!wm_number(rect,"height",1,UINT32_MAX,&height)||
		!wm_number(item,"pid",INT32_MIN,INT32_MAX,&pid)||!wm_number(item,"frame",0,INT64_MAX,&frame)||
		!wm_flag(item,"visible",&visible)||!(placement=ipcbus_view_string(ipcbus_view_get(item,"placement"),NULL))||
		!(title=ipcbus_view_string(ipcbus_view_get(item,"title"),&length))||length>=WINDOW_TITLE_MAX){
		errno=EPROTO;
		return -1;
	}
	memset(info,0,sizeof(*info));
	info->id=(uint32_t)id,info->desktop_id=desktop,info->birth=(uint64_t)birth;
	info->owner_pid=(int32_t)pid,info->frame=(uint64_t)frame;
	if(visible)info->flags|=WINDOW_STATE_VISIBLE;
	if(id==active&&birth==active_birth)info->flags|=WINDOW_STATE_FOCUSED;
	if(wm_flag(item,"stopped",&stopped)&&stopped)info->flags|=WM_WINDOW_FLAG_STOPPED;
	if(wm_number(item,"layouts",0,UINT32_MAX,&layouts)){
		info->flags|=WM_WINDOW_FLAG_LAYOUTS;
		if(layouts&WM_SCENE_LAYOUT_SPLIT)info->flags|=WM_WINDOW_FLAG_SPLITS;
		if(layouts&WM_SCENE_LAYOUT_FLOAT)info->flags|=WM_WINDOW_FLAG_FLOATS;
	}
	if(!strcmp(placement,"maximized"))info->flags|=WM_WINDOW_FLAG_MAXIMIZED;
	if(!strcmp(placement,"left")||!strcmp(placement,"right"))info->flags|=WM_WINDOW_FLAG_SNAPPED;
	info->x=x,info->y=y;
	info->width=(uint32_t)width,info->height=(uint32_t)height;
	memcpy(info->title,title,length);
	ipcbus_view application_view=ipcbus_view_get(item,"application");
	application=ipcbus_view_string(application_view,&length);
	if(application_view.at&&!application){errno=EPROTO;return -1;}
	if(application){
		if(length>=WINDOW_APPLICATION_ID_MAX){errno=EPROTO;return -1;}
		memcpy(info->application,application,length);
	}
	return 0;
}

int gui_wm_client_scene_tasks(
	const char*path,struct wm_window_info*windows,size_t capacity,
	size_t*count
){
	ipcbus_view scene,tasks,ref;
	int64_t desktop,active=0,active_birth=0,epoch,rev;
	void*buffer;
	int bus,r=-1;
	size_t length;
	if(count)*count=0;
	if(capacity&&!windows){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0||!(buffer=malloc(WM_SCENE_LIMIT)))return -1;
	if(ipcbus_read_property_into(bus,path?:WM_BUS_PATH,"Scene",buffer,WM_SCENE_LIMIT,&scene)<0)goto out;
	tasks=ipcbus_view_get(scene,"tasks");
	ref=ipcbus_view_get(scene,"active");
	if(!wm_number(scene,"epoch",1,INT64_MAX,&epoch)||!wm_number(scene,"rev",1,INT64_MAX,&rev)||
		!wm_number(scene,"desktop",0,UINT32_MAX,&desktop)||ipcbus_view_type(tasks)!=IPCBUS_TYPE_ARRAY||
		(ipcbus_view_type(ref)!=IPCBUS_TYPE_NULL&&(!wm_number(ref,"id",1,UINT32_MAX,&active)||
			!wm_number(ref,"birth",1,INT64_MAX,&active_birth)))){
		errno=EPROTO;
		goto out;
	}
	length=ipcbus_view_count(tasks);
	if(length>WM_SCENE_TASK_MAX){errno=EPROTO;goto out;}
	for(size_t index=0;index<length&&index<capacity;index++){
		if(wm_scene_task_read(ipcbus_view_at(tasks,index),(uint32_t)desktop,active,active_birth,&windows[index])<0)goto out;
		windows[index].revision=(uint64_t)rev;
	}
	/* As many as there are, which may be more than fit. */
	if(count)*count=length;
	r=0;
out:
	free(buffer);
	return r;
}

int gui_wm_client_lock_pending(const char*path,bool*pending){
	ipcbus_view scene;
	void*buffer;
	int bus,r=-1;
	if(!pending){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0||!(buffer=malloc(WM_SCENE_LIMIT)))return -1;
	if(ipcbus_read_property_into(bus,path?:WM_BUS_PATH,"Scene",buffer,WM_SCENE_LIMIT,&scene)<0)goto out;
	if(!wm_flag(scene,"lockPending",pending)){errno=EPROTO;goto out;}
	r=0;
out:
	free(buffer);
	return r;
}

int gui_wm_client_attach_shell(const char*path,uint32_t id,uint64_t birth){
	ipcbus_writer writer;
	if(!id||!birth||birth>INT64_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"surface");
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,id);
	ipcbus_write_key(&writer,"birth");
	ipcbus_write_int(&writer,(int64_t)birth);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"AttachShell",&writer,NULL,150);
}

int gui_wm_client_activate(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"Activate",window_id,birth,NULL);
}

int gui_wm_client_activate_seen(const char*path,uint32_t window_id,uint64_t rev){
	ipcbus_writer writer;
	if(!rev||rev>INT64_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"rev");
	ipcbus_write_int(&writer,(int64_t)rev);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"Activate",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_focus(const char*path,uint32_t window_id){
	return wm_call_window(path,"FocusWindow",window_id,NULL);
}

int gui_wm_client_close(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"Close",window_id,birth,NULL);
}

int gui_wm_client_request_close(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"RequestClose",window_id,birth,NULL);
}

int gui_wm_client_move(
	const char*path,uint32_t window_id,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint32_t desktop
){
	ipcbus_writer writer;
	if(!window_id||!width||!height){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"x");ipcbus_write_int(&writer,x);
	ipcbus_write_key(&writer,"y");ipcbus_write_int(&writer,y);
	ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,width);
	ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,height);
	ipcbus_write_key(&writer,"desktop");ipcbus_write_int(&writer,desktop);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"MoveWindow",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_migrate(
	const char*path,const char*source_path,uint32_t window_id,
	int64_t x,int64_t y,uint32_t width,uint32_t height,uint32_t desktop,
	uint32_t*replacement
){
	ipcbus_writer writer;ipcbus_result result={0};int64_t id;int bus;
	if(!source_path||!window_id||!width||!height||!replacement){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"sourcePath");ipcbus_write_string(&writer,source_path);
	ipcbus_write_key(&writer,"x");ipcbus_write_int(&writer,x);
	ipcbus_write_key(&writer,"y");ipcbus_write_int(&writer,y);
	ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,width);
	ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,height);
	ipcbus_write_key(&writer,"desktop");ipcbus_write_int(&writer,desktop);
	ipcbus_write_map_end(&writer);
	if(wm_call(path,"MigrateWindow",&writer,&result,WM_CLIENT_ACTION_TIMEOUT_MS)<0)return -1;
	bus=gui_bus();
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"id"),&id)||id<=0||id>UINT32_MAX){
		ipcbus_result_release(bus,&result);errno=EPROTO;return -1;
	}
	*replacement=(uint32_t)id;
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_wm_client_freeze_input(const char*path,uint32_t window_id){
	return wm_call_window(path,"FreezeInput",window_id,NULL);
}

int gui_wm_client_route_input(
	const char*path,uint32_t window_id,uint64_t generation
){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,(int64_t)generation);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"RouteInput",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_placeholder(const char*path,uint32_t window_id,bool visible){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"visible");ipcbus_write_bool(&writer,visible);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"Placeholder",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_show(const char*path,uint32_t window_id){
	return wm_call_window(path,"Show",window_id,NULL);
}

int gui_wm_client_show_fullscreen(const char*path,uint32_t window_id){
	return wm_call_window(path,"ShowFullscreen",window_id,NULL);
}

int gui_wm_client_set_transient(
	const char*path,uint32_t window_id,uint32_t parent_id,bool modal
){
	ipcbus_writer writer;
	if(!window_id||(parent_id==window_id)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"parent");ipcbus_write_int(&writer,parent_id);
	ipcbus_write_key(&writer,"modal");ipcbus_write_bool(&writer,modal);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetTransient",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_show_modal(const char*path,uint32_t window_id){
	return wm_call_window(path,"ShowModal",window_id,NULL);
}

int gui_wm_client_hide_modal(const char*path,uint32_t window_id){
	return wm_call_window(path,"HideModal",window_id,NULL);
}

int gui_wm_client_lock_surface(const char*path,uint32_t window_id,bool enabled){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"enabled");
	ipcbus_write_bool(&writer,enabled);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"LockSurface",&writer,NULL,WM_CLIENT_LOCK_TIMEOUT_MS);
}

int gui_wm_client_minimize(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"Minimize",window_id,birth,NULL);
}

int gui_wm_client_toggle_maximize(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"ToggleMaximize",window_id,birth,NULL);
}

int gui_wm_client_snap_left(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapLeft",window_id,birth,NULL);
}

int gui_wm_client_snap_right(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapRight",window_id,birth,NULL);
}

int gui_wm_client_snap_top_left(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapTopLeft",window_id,birth,NULL);
}

int gui_wm_client_snap_top_right(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapTopRight",window_id,birth,NULL);
}

int gui_wm_client_snap_bottom_left(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapBottomLeft",window_id,birth,NULL);
}

int gui_wm_client_snap_bottom_right(const char*path,uint32_t window_id,uint64_t birth){
	return wm_call_target(path,"SnapBottomRight",window_id,birth,NULL);
}

int gui_wm_client_restore_or_minimize(
	const char*path,uint32_t window_id,uint64_t birth,bool*minimized
){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	bool value;
	if(minimized)*minimized=false;
	if(wm_call_target(path,"RestoreOrMinimize",window_id,birth,&result)<0)return -1;
	if(!wm_flag(result.value,"minimized",&value)){
		wm_release(&result);
		errno=EPROTO;
		return -1;
	}
	wm_release(&result);
	if(minimized)*minimized=value;
	return 0;
}

int gui_wm_client_split(
	const char*path,uint32_t left_id,uint32_t right_id,uint32_t ratio
){
	ipcbus_writer writer;
	if(!left_id||!right_id||left_id==right_id||
		ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"left");ipcbus_write_int(&writer,left_id);
	ipcbus_write_key(&writer,"right");ipcbus_write_int(&writer,right_id);
	ipcbus_write_key(&writer,"ratio");ipcbus_write_int(&writer,ratio);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"Split",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_set_split_ratio(const char*path,uint32_t ratio){
	ipcbus_writer writer;
	if(ratio>=GUI_TABLET_SPLIT_RATIO_SCALE){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ratio");ipcbus_write_int(&writer,ratio);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetSplitRatio",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_float(const char*path,uint32_t window_id){
	return wm_call_window(path,"Float",window_id,NULL);
}

int gui_wm_client_show_desktop(const char*path){
	return wm_call(path,"ShowDesktop",NULL,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_show_recents(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height
){
	ipcbus_writer args;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"x");
	ipcbus_write_int(&args,x);
	ipcbus_write_key(&args,"y");
	ipcbus_write_int(&args,y);
	ipcbus_write_key(&args,"width");
	ipcbus_write_int(&args,width);
	ipcbus_write_key(&args,"height");
	ipcbus_write_int(&args,height);
	ipcbus_write_map_end(&args);
	return wm_call(path,"ShowRecents",&args,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_set_launch_origin(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height,bool cold
){
	ipcbus_writer args;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"x");
	ipcbus_write_int(&args,x);
	ipcbus_write_key(&args,"y");
	ipcbus_write_int(&args,y);
	ipcbus_write_key(&args,"width");
	ipcbus_write_int(&args,width);
	ipcbus_write_key(&args,"height");
	ipcbus_write_int(&args,height);
	ipcbus_write_key(&args,"cold");
	ipcbus_write_bool(&args,cold);
	ipcbus_write_map_end(&args);
	return wm_call(path,"SetLaunchOrigin",&args,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_set_recents_origin(
	const char*path,int32_t x,int32_t y,uint32_t width,uint32_t height
){
	ipcbus_writer args;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"x");
	ipcbus_write_int(&args,x);
	ipcbus_write_key(&args,"y");
	ipcbus_write_int(&args,y);
	ipcbus_write_key(&args,"width");
	ipcbus_write_int(&args,width);
	ipcbus_write_key(&args,"height");
	ipcbus_write_int(&args,height);
	ipcbus_write_map_end(&args);
	return wm_call(path,"SetRecentsOrigin",&args,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_enter_kiosk(const char*path,uint32_t window_id){
	return wm_call_window(path,"EnterKiosk",window_id,NULL);
}

int gui_wm_client_arm_kiosk(const char*path){
	return wm_call(path,"ArmKiosk",NULL,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_exit_kiosk(const char*path){
	return wm_call(path,"ExitKiosk",NULL,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_kiosk_status(
	const char*path,gui_wm_kiosk_status*status
){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t id,birth;bool active;
	if(!status){errno=EINVAL;return -1;}
	*status=(gui_wm_kiosk_status){0};
	if(wm_call(path,"KioskStatus",NULL,&result,WM_CLIENT_TIMEOUT_MS)<0)return -1;
	if(!wm_flag(result.value,"active",&active)||
		!wm_number(result.value,"id",0,UINT32_MAX,&id)||
		!wm_number(result.value,"birth",0,INT64_MAX,&birth)){
		wm_release(&result);errno=EPROTO;return -1;
	}
	wm_release(&result);
	status->active=active;status->window_id=(uint32_t)id;status->window_birth=(uint64_t)birth;
	return 0;
}

int gui_wm_client_ime_show(const char*path,uint32_t window_id){
	return wm_call_window(path,"ImeShow",window_id,NULL);
}

int gui_wm_client_ime_hide(const char*path,uint32_t window_id){
	if(window_id)return wm_call_window(path,"ImeHide",window_id,NULL);
	return wm_call(path,"ImeHide",NULL,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_ime_request(const char*path,bool shown){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"shown");
	ipcbus_write_bool(&writer,shown);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"ImeRequest",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_inject_key(const char*path,uint32_t keycode,bool pressed){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"code");
	ipcbus_write_int(&writer,keycode);
	ipcbus_write_key(&writer,"pressed");
	ipcbus_write_bool(&writer,pressed);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"InjectKey",&writer,NULL,WM_CLIENT_TIMEOUT_MS);
}

int gui_wm_client_send_key(const char*path,uint32_t window_id,uint64_t birth,uint32_t keycode,bool pressed){
	ipcbus_writer writer;
	if(send_key_test_hook)return send_key_test_hook(
		path,window_id,keycode,pressed,send_key_test_opaque
	);
	if(!birth||birth>INT64_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"birth");
	ipcbus_write_int(&writer,(int64_t)birth);
	ipcbus_write_key(&writer,"code");
	ipcbus_write_int(&writer,keycode);
	ipcbus_write_key(&writer,"pressed");
	ipcbus_write_bool(&writer,pressed);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SendKey",&writer,NULL,WM_CLIENT_TIMEOUT_MS);
}

int gui_wm_client_send_input(
	const char*path,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,uint64_t timestamp_ms,uint64_t sequence
){
	ipcbus_writer writer;
	if(timestamp_ms>INT64_MAX||sequence>INT64_MAX||
		(source_kind!=WINDOW_INPUT_SOURCE_GAMEPAD&&
		source_kind!=WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
		source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD)||
		(input_type!=EV_SYN&&input_type!=EV_KEY&&input_type!=EV_ABS&&
			input_type!=EV_REL)){
		errno=EINVAL;
		return -1;
	}
	if((input_type==EV_SYN&&(input_code>SYN_MAX||input_value!=0))||
		(input_type==EV_KEY&&(input_code>KEY_MAX||input_value<0||input_value>2))||
		(input_type==EV_ABS&&input_code>ABS_MAX)||
		(input_type==EV_REL&&(
			source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD||input_code>REL_MAX
		))){
		errno=EINVAL;
		return -1;
	}
	if(send_input_test_hook)return send_input_test_hook(
		path,window_id,source_kind,source_bustype,source_vendor,
		source_product,source_version,input_type,input_code,input_value,
		touchpad_test_opaque
	);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"sourceKind");
	ipcbus_write_int(&writer,source_kind);
	ipcbus_write_key(&writer,"sourceBustype");
	ipcbus_write_int(&writer,source_bustype);
	ipcbus_write_key(&writer,"sourceVendor");
	ipcbus_write_int(&writer,source_vendor);
	ipcbus_write_key(&writer,"sourceProduct");
	ipcbus_write_int(&writer,source_product);
	ipcbus_write_key(&writer,"sourceVersion");
	ipcbus_write_int(&writer,source_version);
	ipcbus_write_key(&writer,"inputType");
	ipcbus_write_int(&writer,input_type);
	ipcbus_write_key(&writer,"inputCode");
	ipcbus_write_int(&writer,input_code);
	ipcbus_write_key(&writer,"inputValue");
	ipcbus_write_int(&writer,input_value);
	ipcbus_write_key(&writer,"timestampMs");
	ipcbus_write_int(&writer,(int64_t)timestamp_ms);
	ipcbus_write_key(&writer,"sequence");
	ipcbus_write_int(&writer,(int64_t)sequence);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SendInput",&writer,NULL,WM_CLIENT_TIMEOUT_MS);
}

int gui_wm_client_touchpad_route(
	const char*path,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed
){
	ipcbus_writer writer;
	if(touchpad_route_test_hook)return touchpad_route_test_hook(
		path,source_bustype,source_vendor,source_product,source_version,
		grabbed,touchpad_test_opaque
	);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"sourceBustype");ipcbus_write_int(&writer,source_bustype);
	ipcbus_write_key(&writer,"sourceVendor");ipcbus_write_int(&writer,source_vendor);
	ipcbus_write_key(&writer,"sourceProduct");ipcbus_write_int(&writer,source_product);
	ipcbus_write_key(&writer,"sourceVersion");ipcbus_write_int(&writer,source_version);
	ipcbus_write_key(&writer,"grabbed");ipcbus_write_bool(&writer,grabbed);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"TouchpadRoute",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_handheld_lifecycle_state(
	const char*path,uint32_t window_id,const char*method,uint32_t generation,
	bool*paused,int32_t*owner_pid,bool*target_gone
){
	ipcbus_result result={0};
	ipcbus_view field;
	const char*text;
	int64_t reply_generation;
	int64_t reply_owner;
	bool accepted;
	bool reply_paused=false,reply_gone=false;
	ipcbus_writer writer;
	if(!window_id||!method||!generation||
		(strcmp(method,"Pause")&&strcmp(method,"Resume"))){
		errno=EINVAL;
		return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"method");ipcbus_write_string(&writer,method);
	ipcbus_write_key(&writer,"channel");ipcbus_write_string(&writer,"HandheldLifecycle");
	ipcbus_write_key(&writer,"contract");ipcbus_write_string(&writer,"ipcbus-v1");
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,generation);
	ipcbus_write_map_end(&writer);
	if(wm_call(path,"HandheldLifecycle",&writer,&result,WM_CLIENT_ACTION_TIMEOUT_MS)<0)return -1;
	field=ipcbus_view_get(result.value,"accepted");
	if(!ipcbus_view_bool(field,&accepted)||!accepted){
		wm_release(&result);errno=EPROTO;return -1;
	}
	text=ipcbus_view_string(ipcbus_view_get(result.value,"method"),NULL);
	if(!text||strcmp(text,method)){wm_release(&result);errno=EPROTO;return -1;}
	text=ipcbus_view_string(ipcbus_view_get(result.value,"channel"),NULL);
	if(!text||strcmp(text,"HandheldLifecycle")){wm_release(&result);errno=EPROTO;return -1;}
	text=ipcbus_view_string(ipcbus_view_get(result.value,"contract"),NULL);
	if(!text||strcmp(text,"ipcbus-v1")){wm_release(&result);errno=EPROTO;return -1;}
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&reply_generation)||
		reply_generation!=(int64_t)generation){wm_release(&result);errno=EPROTO;return -1;}
	if(!ipcbus_view_bool(ipcbus_view_get(result.value,"paused"),&reply_paused)||
		!ipcbus_view_int(ipcbus_view_get(result.value,"ownerPid"),&reply_owner)){
		wm_release(&result);errno=EPROTO;return -1;
	}
	(void)ipcbus_view_bool(ipcbus_view_get(result.value,"targetGone"),&reply_gone);
	wm_release(&result);
	if(paused)*paused=reply_paused;
	if(owner_pid)*owner_pid=(int32_t)reply_owner;
	if(target_gone)*target_gone=reply_gone;
	return 0;
}

int gui_wm_client_handheld_lifecycle(
	const char*path,uint32_t window_id,const char*method,uint32_t generation
){
	return gui_wm_client_handheld_lifecycle_state(
		path,window_id,method,generation,NULL,NULL,NULL
	);
}

int gui_wm_client_handheld_lifecycle_ack(
	const char*path,uint32_t window_id,const char*method,uint32_t generation
){
	ipcbus_writer writer;
	if(!window_id||!method||!generation||
		(strcmp(method,"Pause")&&strcmp(method,"Resume"))){
		errno=EINVAL;
		return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"method");ipcbus_write_string(&writer,method);
	ipcbus_write_key(&writer,"channel");ipcbus_write_string(&writer,"HandheldLifecycle");
	ipcbus_write_key(&writer,"contract");ipcbus_write_string(&writer,"ipcbus-v1");
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,generation);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"HandheldLifecycleAck",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

void gui_wm_client_test_set_send_key_hook(
	gui_wm_client_send_key_test_hook hook,void*opaque
){
	send_key_test_hook=hook;
	send_key_test_opaque=opaque;
}

void gui_wm_client_test_set_touchpad_hooks(
	gui_wm_client_send_input_test_hook send_input,
	gui_wm_client_touchpad_route_test_hook route,void*opaque
){
	send_input_test_hook=send_input;
	touchpad_route_test_hook=route;
	touchpad_test_opaque=opaque;
}

int gui_wm_client_ime_status(const char*path,gui_wm_ime_status*status){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t id,birth=0;
	int bus;
	if(!status){errno=EINVAL;return -1;}
	*status=(gui_wm_ime_status){0};
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path?:WM_BUS_PATH,"ImeStatus",&result)<0)return -1;
	{
		ipcbus_view birth_value=ipcbus_view_get(result.value,"birth");
		if(!wm_number(result.value,"id",0,UINT32_MAX,&id)||
			(birth_value.at&&!wm_number(result.value,"birth",0,INT64_MAX,&birth))||
			!wm_flag(result.value,"visible",&status->visible)){
		wm_release(&result);
		*status=(gui_wm_ime_status){0};
		errno=EPROTO;
		return -1;
		}
	}
	(void)wm_flag(result.value,"touch",&status->touch);
	if(!wm_flag(result.value,"field",&status->field))status->field=status->visible;
	(void)wm_flag(result.value,"keyboard",&status->keyboard);
	(void)wm_flag(result.value, "terminal", &status->terminal);
	wm_release(&result);
	status->window_id=(uint32_t)id;
	status->birth=(uint64_t)birth;
	return 0;
}

int gui_wm_client_activity_status(
	const char*path,uint64_t*timestamp_ms
){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t timestamp;
	int bus;
	if(timestamp_ms)*timestamp_ms=0;
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path?:WM_BUS_PATH,"Activity",&result)<0)return -1;
	if(!wm_number(result.value,"timestamp",0,INT64_MAX,&timestamp)){
		wm_release(&result);
		errno=EPROTO;
		return -1;
	}
	wm_release(&result);
	if(timestamp_ms)*timestamp_ms=(uint64_t)timestamp;
	return 0;
}

int gui_wm_client_choose_layout(
	const char*path,uint32_t mode,uint32_t source_id,uint32_t target_id
){
	ipcbus_writer writer;
	if((mode!=WM_LAYOUT_MODE_SPLIT&&mode!=WM_LAYOUT_MODE_FLOAT&&
		mode!=WM_LAYOUT_MODE_QUICK)||!source_id||!target_id){
		errno=EINVAL;return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"schema");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"mode");ipcbus_write_int(&writer,mode);
	ipcbus_write_key(&writer,"source");ipcbus_write_int(&writer,source_id);
	ipcbus_write_key(&writer,"target");ipcbus_write_int(&writer,target_id);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"ChooseLayout",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_navigation_state(
	const char*path,gui_wm_navigation_state*state
){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t schema,epoch,revision,action,window,edge=0;
	int64_t mode,changes;
	const char*mode_name;
	size_t mode_length;
	int bus;
	ipcbus_view chooser;
	ipcbus_view edge_view;
	if(!state){errno=EINVAL;return -1;}
	*state=(gui_wm_navigation_state){0};
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path?:WM_BUS_PATH,"NavigationState",&result)<0)return -1;
	if(!wm_number(result.value,"schema",0,UINT32_MAX,&schema)||schema!=1||
		!wm_number(result.value,"epoch",0,INT64_MAX,&epoch)||
		!wm_number(result.value,"revision",0,INT64_MAX,&revision)||
		!wm_number(result.value,"action",0,UINT32_MAX,&action)||
		!wm_number(result.value,"window",0,UINT32_MAX,&window)||
		!wm_number(result.value,"changes",0,UINT32_MAX,&changes)||
		!(mode_name=ipcbus_view_string(ipcbus_view_get(result.value,"mode"),&mode_length))||
		!wm_flag(result.value,"immersive",&state->immersive)||
		!wm_flag(result.value,"handleVisible",&state->handle_visible)||
		!wm_flag(result.value,"backHandler",&state->back_handler)){
		wm_release(&result);errno=EPROTO;return -1;
	}
	edge_view=ipcbus_view_get(result.value,"edge");
	if(edge_view.at&&(!ipcbus_view_int(edge_view,&edge)||edge<0||edge>UINT32_MAX)){
		wm_release(&result);errno=EPROTO;return -1;
	}
	chooser=ipcbus_view_get(result.value,"Chooser");
	if(chooser.at){
		int64_t value;
		ipcbus_view targets;
		if(!wm_number(chooser,"mode",0,UINT32_MAX,&value)){
			wm_release(&result);errno=EPROTO;return -1;
		}
		state->layout_mode=(uint32_t)value;
		if(!wm_number(chooser,"source",0,UINT32_MAX,&value)||value<0){
			wm_release(&result);errno=EPROTO;return -1;
		}
		state->layout_source=(uint32_t)value;
		if(!wm_number(chooser,"selected",0,UINT32_MAX,&value)||value<0){
			wm_release(&result);errno=EPROTO;return -1;
		}
		state->layout_selected=(uint32_t)value;
		targets=ipcbus_view_get(chooser,"targets");
		if(ipcbus_view_type(targets)!=IPCBUS_TYPE_ARRAY||
			ipcbus_view_count(targets)>sizeof(state->layout_targets)/sizeof(state->layout_targets[0])){
			wm_release(&result);errno=EPROTO;return -1;
		}
		state->layout_target_count=ipcbus_view_count(targets);
		for(size_t index=0;index<state->layout_target_count;index++)
			if(!ipcbus_view_int(ipcbus_view_at(targets,index),&value)||value<0||value>UINT32_MAX){
				wm_release(&result);errno=EPROTO;return -1;
			}else state->layout_targets[index]=(uint32_t)value;
	}
	wm_release(&result);
	state->schema=(uint32_t)schema;
	state->epoch=(uint64_t)epoch;
	state->revision=(uint64_t)revision;
	state->action=(uint32_t)action;
	state->window_id=(uint32_t)window;
	state->edge=(uint32_t)edge;
	state->changes=(uint32_t)changes;
	if(mode_length==7&&!memcmp(mode_name,"buttons",7))mode=WINDOW_NAVIGATION_MODE_BUTTONS;
	else if(mode_length==8&&!memcmp(mode_name,"gestures",8))mode=WINDOW_NAVIGATION_MODE_GESTURES;
	else {errno=EPROTO;return -1;}
	state->mode=(uint32_t)mode;
	return 0;
}

int gui_wm_client_set_workarea(
	const char*path,uint32_t window_id,uint32_t top,uint32_t bottom
){
	ipcbus_writer writer;
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"top");
	ipcbus_write_int(&writer,top);
	ipcbus_write_key(&writer,"bottom");
	ipcbus_write_int(&writer,bottom);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetWorkarea",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_set_rotation_lock(const char*path,uint32_t window_id,bool locked){
	ipcbus_writer writer;
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"locked");
	ipcbus_write_bool(&writer,locked);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetRotationLock",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_workarea(const char*path,uint32_t*top,uint32_t*bottom){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t value_top,value_bottom;
	int bus,r=0;
	if(!top||!bottom){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path?:WM_BUS_PATH,"Workarea",&result)<0)return -1;
	if(!wm_number(result.value,"top",0,UINT32_MAX,&value_top)||
		!wm_number(result.value,"bottom",0,UINT32_MAX,&value_bottom)){errno=EPROTO;r=-1;}
	else *top=(uint32_t)value_top,*bottom=(uint32_t)value_bottom;
	ipcbus_result_release(bus,&result);
	return r;
}

int gui_wm_client_set_safe_area(
	const char*path,uint32_t window_id,
	uint32_t left,uint32_t top,uint32_t right,uint32_t bottom
){
	ipcbus_writer writer;
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"left");
	ipcbus_write_int(&writer,left);
	ipcbus_write_key(&writer,"top");
	ipcbus_write_int(&writer,top);
	ipcbus_write_key(&writer,"right");
	ipcbus_write_int(&writer,right);
	ipcbus_write_key(&writer,"bottom");
	ipcbus_write_int(&writer,bottom);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetSafeArea",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

int gui_wm_client_safe_area(const char*path,gui_safe_insets*insets){
	ipcbus_result result={.timeout_ms=WM_CLIENT_TIMEOUT_MS};
	int64_t left,top,right,bottom;
	int bus,r=0;
	if(!insets){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path?:WM_BUS_PATH,"SafeArea",&result)<0)return -1;
	if(!wm_number(result.value,"left",0,UINT32_MAX,&left)||
		!wm_number(result.value,"top",0,UINT32_MAX,&top)||
		!wm_number(result.value,"right",0,UINT32_MAX,&right)||
		!wm_number(result.value,"bottom",0,UINT32_MAX,&bottom)){
		errno=EPROTO;
		r=-1;
	}else *insets=(gui_safe_insets){
		.left=(uint32_t)left,.top=(uint32_t)top,
		.right=(uint32_t)right,.bottom=(uint32_t)bottom,
	};
	ipcbus_result_release(bus,&result);
	return r;
}

int gui_wm_client_set_cutout_extend(
	const char*path,uint32_t window_id,bool extend
){
	ipcbus_writer writer;
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"extend");
	ipcbus_write_bool(&writer,extend);
	ipcbus_write_map_end(&writer);
	return wm_call(path,"SetCutoutExtend",&writer,NULL,WM_CLIENT_ACTION_TIMEOUT_MS);
}

/*
 * The pixels a snapshot or screenshot answered, mapped: their description
 * in *info, the mapping in *map of *map_size bytes. -1 and errno with
 * nothing mapped.
 */
static int wm_pixels_map(
	ipcbus_view value,uint32_t window_id,struct wm_snapshot_info*info,const uint8_t**pixels,
	void**map,size_t*map_size
){
	int64_t width,height,stride,frame;
	ipcbus_shm_ref ref;
	void*address;
	int saved;
	if(!wm_number(value,"width",1,WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH*8,&width)||
		!wm_number(value,"height",1,WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT*8,&height)||
		!wm_number(value,"stride",width*4,UINT32_MAX,&stride)||
		!wm_number(value,"frame",0,INT64_MAX,&frame)||
		ipcbus_view_take_shm(ipcbus_view_get(value,"pixels"),&ref)<0){
		errno=EPROTO;
		return -1;
	}
	if(ref.size<(uint64_t)stride*(uint64_t)height){
		(void)close(ref.fd);
		errno=EPROTO;
		return -1;
	}
	if(ipcbus_shm_map(&ref,false,&address)<0){
		saved=errno;
		(void)close(ref.fd);
		errno=saved;
		return -1;
	}
	(void)close(ref.fd);
	*info=(struct wm_snapshot_info){
		.version=WM_SNAPSHOT_VERSION,
		.size=sizeof(*info),
		.window_id=window_id,
		.format=WINDOW_FORMAT_BGRA8888,
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.stride=(uint32_t)stride,
		.frame=(uint64_t)frame,
		.data_size=(uint64_t)stride*(uint64_t)height,
	};
	*pixels=address;
	*map=(uint8_t*)address-ref.offset;
	*map_size=(size_t)(ref.offset+ref.size);
	return 0;
}

int gui_wm_client_snapshot(
	const char*path,uint32_t window_id,uint64_t birth,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	struct wm_snapshot_info info;
	ipcbus_result answer={0};
	ipcbus_writer writer;
	const uint8_t*source;
	size_t expected,map_size;
	void*map;
	if(result)memset(result,0,sizeof(*result));
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO||!birth||birth>INT64_MAX||!width||!height||!pixels){
		errno=EINVAL;
		return -1;
	}
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){
		errno=E2BIG;
		return -1;
	}
	expected=(size_t)width*height*4U;
	if(capacity<expected){errno=ENOSPC;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,window_id);
	ipcbus_write_key(&writer,"birth");
	ipcbus_write_int(&writer,(int64_t)birth);
	ipcbus_write_key(&writer,"width");
	ipcbus_write_int(&writer,width);
	ipcbus_write_key(&writer,"height");
	ipcbus_write_int(&writer,height);
	ipcbus_write_map_end(&writer);
	if(wm_call(path,"Snapshot",&writer,&answer,WM_CLIENT_TIMEOUT_MS)<0)return -1;
	if(wm_pixels_map(answer.value,window_id,&info,&source,&map,&map_size)<0){
		wm_release(&answer);
		return -1;
	}
	wm_release(&answer);
	if(info.width!=width||info.height!=height){
		(void)munmap(map,map_size);
		errno=EPROTO;
		return -1;
	}
	for(uint32_t row=0;row<height;row++)
		memcpy((uint8_t*)pixels+(size_t)row*width*4U,source+(size_t)row*info.stride,(size_t)width*4U);
	(void)munmap(map,map_size);
	info.stride=width*4U,info.data_size=expected;
	if(result)*result=info;
	return 0;
}

int gui_wm_client_screenshot(
	const char*path,void**pixels,struct wm_snapshot_info*result
){
	struct wm_snapshot_info info;
	ipcbus_result answer={0};
	const uint8_t*source;
	size_t map_size;
	void*map,*buffer;
	if(!pixels||!result){errno=EINVAL;return -1;}
	*pixels=NULL;
	memset(result,0,sizeof(*result));
	if(wm_call(path,"Screenshot",NULL,&answer,WM_CLIENT_SCREENSHOT_TIMEOUT_MS)<0)return -1;
	if(wm_pixels_map(answer.value,0,&info,&source,&map,&map_size)<0){
		wm_release(&answer);
		return -1;
	}
	wm_release(&answer);
	if(!(buffer=malloc((size_t)info.data_size))){
		(void)munmap(map,map_size);
		return -1;
	}
	memcpy(buffer,source,(size_t)info.data_size);
	(void)munmap(map,map_size);
	*pixels=buffer;
	*result=info;
	return 0;
}

int gui_wm_client_icon(
	const char*path,const char*name,uint32_t size,
	struct wm_icon_info*info,int*fd
){
	ipcbus_result result={0};
	ipcbus_writer writer;
	ipcbus_shm_ref ref;
	int64_t width,height,stride;
	if(!name||!name[0]||!info||!fd||strlen(name)>=WM_ICON_NAME_MAX){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");
	ipcbus_write_string(&writer,name);
	ipcbus_write_key(&writer,"size");
	ipcbus_write_int(&writer,size);
	ipcbus_write_map_end(&writer);
	if(wm_call(path,"Icon",&writer,&result,WM_CLIENT_TIMEOUT_MS)<0)return -1;
	if(!wm_number(result.value,"width",1,UINT32_MAX,&width)||
		!wm_number(result.value,"height",1,UINT32_MAX,&height)||
		!wm_number(result.value,"stride",width*4,UINT32_MAX,&stride)||
		ipcbus_view_take_shm(ipcbus_view_get(result.value,"pixels"),&ref)<0){
		wm_release(&result);
		errno=EPROTO;
		return -1;
	}
	wm_release(&result);
	/* The caller maps the descriptor from its start: the pixels must begin there. */
	if(ref.offset||ref.size<(uint64_t)stride*(uint64_t)height){
		(void)close(ref.fd);
		errno=EPROTO;
		return -1;
	}
	*info=(struct wm_icon_info){
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.stride=(uint32_t)stride,
		.format=WM_ICON_FORMAT_ARGB8888,
		.bytes=(uint64_t)stride*(uint64_t)height,
	};
	*fd=ref.fd;
	return 0;
}

int gui_wm_client_watch(const char*path,ipcbus_event_cb callback,void*userdata){
	int bus;
	if(!callback){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	return ipcbus_subscribe(bus,path?:WM_BUS_PATH,"Changed",callback,userdata);
}

uint32_t gui_wm_client_changes(const ipcbus_message*message){
	int64_t changes;
	if(!message)return 0;
	if(message->type==IPCBUS_MSG_EVENT){
		if(!ipcbus_view_int(ipcbus_view_get(message->value,"changes"),&changes)||changes<0)return WM_CHANGE_ALL;
		return (uint32_t)changes&WM_CHANGE_ALL;
	}
	return message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_UP||
		message->type==IPCBUS_MSG_HANGUP?WM_CHANGE_ALL:0;
}
