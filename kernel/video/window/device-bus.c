/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Windows on the bus. Each output serves its methods at WINDOW_BUS_PREFIX
 * and its index, and sends what happens to a client's window on its Events
 * channel, to that client's bus only:
 *
 *   Open                       {client}: a client of the caller's bus
 *   Close {client}
 *   every other method takes {client, ...}; see the method table below,
 *   and each method's handler for its arguments and answer.
 *   Events                     {client, events: blob of struct window_event},
 *                              or {event: a global struct window_event}
 *
 * /kernel/window Outputs lists the outputs: [{index, path, generation, serial}, ...].
 * OutputsChanged invalidates that list after output publication or removal.
 *
 * Every status is 0 or a negative errno. A client belongs to the bus that
 * opened it, which alone may name it, and goes when that bus closes.
 */

#define TAG "window-bus"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-edid.h>
#include"device-private.h"

#define WINDOW_BUS_ROOT "/kernel/window"
/* Per-method checks bind the public window API to the caller's cgroup. */
#define WINDOW_BUS_MODE 0777U
#define WINDOW_BUS_EVENT_MODE 0660U
#define WINDOW_BUS_OWNER_MODE 0777U
#define WINDOW_BUS_ROOT_MODE 0750U
#define WINDOW_BUS_ROOT_EVENT_MODE 0640U

static bool window_bus_display_consumer(ipcbus_kcall*call){
	uid_t uid=UINT_MAX;
	ipcbus_kcall_creds(call,&uid,NULL);
	return !uid||ipcbus_kcall_role(call)==AUX_ROLE_SERVICE||
		ipcbus_kcall_peer_in_unit(call,"desktop-session");
}

/* ------------------------------------------------------------ arguments */

int window_arg_require(int result){
	return result==ENOENT?EINVAL:result;
}

static ipcbus_view window_arg(const window_request*request,const char*key){
	return ipcbus_view_get(request->args,key);
}

/* Whether the argument is there, and null. */
bool window_arg_null(const window_request*request,const char*key){
	ipcbus_view field=window_arg(request,key);
	return field.at&&ipcbus_view_is_null(field);
}

int window_arg_uint(const window_request*request,const char*key,uint64_t maximum,uint64_t*value){
	ipcbus_view field=window_arg(request,key);
	int64_t number;
	if(!field.at)return ENOENT;
	if(!ipcbus_view_int(field,&number)||number<0||(uint64_t)number>maximum)return EINVAL;
	*value=(uint64_t)number;
	return 0;
}

int window_arg_u32(const window_request*request,const char*key,uint32_t*value){
	uint64_t number;
	int r=window_arg_uint(request,key,UINT32_MAX,&number);
	if(!r)*value=(uint32_t)number;
	return r;
}

int window_arg_int(const window_request*request,const char*key,int64_t*value){
	ipcbus_view field=window_arg(request,key);
	if(!field.at)return ENOENT;
	return ipcbus_view_int(field,value)?0:EINVAL;
}

int window_arg_bool(const window_request*request,const char*key,bool*value){
	ipcbus_view field=window_arg(request,key);
	if(!field.at)return ENOENT;
	return ipcbus_view_bool(field,value)?0:EINVAL;
}

int window_arg_string(const window_request*request,const char*key,char*text,size_t capacity){
	ipcbus_view field=window_arg(request,key);
	const char*string;
	size_t length;
	if(!field.at)return ENOENT;
	if(!(string=ipcbus_view_string(field,&length))||length>=capacity||memchr(string,0,length))return EINVAL;
	memcpy(text,string,length),text[length]=0;
	return 0;
}

int window_arg_blob(const window_request*request,const char*key,const void**data,size_t*length){
	ipcbus_view field=window_arg(request,key);
	if(!field.at)return ENOENT;
	if(ipcbus_view_type(field)!=IPCBUS_TYPE_BLOB)return EINVAL;
	*data=ipcbus_view_blob(field,length);
	return 0;
}

int window_arg_shm(
	const window_request*request,const char*key,bool writable,
	shmem_kmapping**mapping,void**address,size_t*size
){
	return window_arg_shm_limited(request,key,writable,SIZE_MAX,mapping,address,size);
}

int window_arg_shm_limited(
	const window_request*request,const char*key,bool writable,size_t maximum,
	shmem_kmapping**mapping,void**address,size_t*size
){
	ipcbus_view field=window_arg(request,key);
	ipcbus_kshm shared;
	int r;
	if(!field.at)return ENOENT;
	if((r=ipcbus_kcall_shm(request->call,field,&shared))!=0)return r;
	if(writable&&!shared.writable)r=EACCES;
	else if(!shared.size||shared.size>SIZE_MAX)r=EINVAL;
	else if(shared.size>maximum)r=E2BIG;
	/* The pages stay with the mapping; the file need not. */
	else r=shmem_kmap(shared.file,shared.offset,(size_t)shared.size,writable,mapping,address);
	if(!r)*size=(size_t)shared.size;
	file_unref(shared.file);
	return r;
}

void window_arg_shm_release(shmem_kmapping*mapping){
	if(mapping)shmem_kunmap(mapping);
}

/* -------------------------------------------------------------- answers */

void window_reply_key(window_request*request,const char*key){
	if(!request->replying){
		ipcbus_writer_init(&request->reply,NULL,0);
		ipcbus_write_map_begin(&request->reply);
		request->replying=true;
	}
	ipcbus_write_key(&request->reply,key);
}

void window_reply_uint(window_request*request,const char*key,uint64_t value){
	window_reply_key(request,key);
	ipcbus_write_int(&request->reply,value>INT64_MAX?INT64_MAX:(int64_t)value);
}

void window_reply_int(window_request*request,const char*key,int64_t value){
	window_reply_key(request,key);
	ipcbus_write_int(&request->reply,value);
}

void window_reply_bool(window_request*request,const char*key,bool value){
	window_reply_key(request,key);
	ipcbus_write_bool(&request->reply,value);
}

void window_reply_string(window_request*request,const char*key,const char*value){
	window_reply_key(request,key);
	ipcbus_write_string(&request->reply,value?value:"");
}

void window_reply_null(window_request*request,const char*key){
	window_reply_key(request,key);
	ipcbus_write_null(&request->reply);
}

void window_reply_blob(window_request*request,const char*key,const void*data,size_t length){
	window_reply_key(request,key);
	ipcbus_write_blob(&request->reply,data,length);
}

void window_reply_ui_probe(window_request*request,window_client*client){
	uint64_t attachment,revision,serial,due;
	uint32_t state;
	if(!request||!client)return;
	spinlock_lock(&client->event_lock);
	attachment=client->ui_attachment,revision=client->ui_revision;
	serial=client->ui_serial,due=client->ui_due_ns,state=client->ui_state;
	spinlock_unlock(&client->event_lock);
	window_reply_key(request,"uiProbe");
	ipcbus_write_map_begin(&request->reply);
	ipcbus_write_key(&request->reply,"attachment");ipcbus_write_int(&request->reply,(int64_t)attachment);
	ipcbus_write_key(&request->reply,"revision");ipcbus_write_int(&request->reply,(int64_t)revision);
	ipcbus_write_key(&request->reply,"serial");ipcbus_write_int(&request->reply,(int64_t)serial);
	ipcbus_write_key(&request->reply,"dueNs");ipcbus_write_int(&request->reply,(int64_t)due);
	ipcbus_write_key(&request->reply,"state");ipcbus_write_int(&request->reply,(int64_t)state);
	ipcbus_write_map_end(&request->reply);
}

void window_reply_ui_probe_direct(window_request*request,window_client*client){
	uint64_t attachment,revision,serial,due;
	uint32_t state;
	if(!request||!client)return;
	spinlock_lock(&client->event_lock);
	attachment=client->ui_attachment,revision=client->ui_revision;
	serial=client->ui_serial,due=client->ui_due_ns,state=client->ui_state;
	spinlock_unlock(&client->event_lock);
	window_reply_uint(request,"attachment",attachment);
	window_reply_uint(request,"revision",revision);
	window_reply_uint(request,"serial",serial);
	window_reply_uint(request,"dueNs",due);
	window_reply_uint(request,"state",state);
}

void window_reply_array_begin(window_request*request,const char*key){
	window_reply_key(request,key);
	ipcbus_write_array_begin(&request->reply);
}

void window_reply_array_uint(window_request*request,uint64_t value){
	ipcbus_write_int(&request->reply,value>INT64_MAX?INT64_MAX:(int64_t)value);
}

void window_reply_array_end(window_request*request){
	ipcbus_write_array_end(&request->reply);
}

void window_reply_map_begin(window_request*request,const char*key){
	window_reply_key(request,key);
	ipcbus_write_map_begin(&request->reply);
}

void window_reply_map_uint(window_request*request,const char*key,uint64_t value){
	ipcbus_write_key(&request->reply,key);
	ipcbus_write_int(&request->reply,value>INT64_MAX?INT64_MAX:(int64_t)value);
}

void window_reply_map_string(window_request*request,const char*key,const char*value){
	ipcbus_write_key(&request->reply,key);
	ipcbus_write_string(&request->reply,value?value:"");
}

void window_reply_map_end(window_request*request){
	ipcbus_write_map_end(&request->reply);
}

int window_reply_input_modes(window_request*request){
	if(!request)return EINVAL;
	window_reply_key(request,"inputModes");
	return window_device_input_modes_write(&request->reply,request->device);
}

int window_reply_shm(window_request*request,const char*key,file*memfd,uint64_t size,bool writable){
	if(unlikely(!memfd))RET(EINVAL);
	if(request->file_count>=ARRAY_SIZE(request->files))RET(ENOSPC);
	window_reply_key(request,key);
	ipcbus_write_shm(&request->reply,(int)request->file_count,0,size,writable);
	request->files[request->file_count++]=memfd;
	return 0;
}

/* ------------------------------------------------------------- clients */

static int window_method_open(window_request*request){
	window_client*client;
	pid_t pid=0,tgid=0,sid=0;
	uid_t uid;
	gid_t gid;
	int r;
	ipcbus_kcall_creds(request->call,&uid,&gid);
	ipcbus_kcall_sender(request->call,&pid,&tgid,&sid);
	(void)sid;
	if(pid<=0||tgid<=0){
		task*current=task_current();
		if(current)pid=task_get_pid(current),tgid=current->tgid;
	}
	if(pid<=0||tgid<=0)return EACCES;
	ipcbus_kcall_creds(request->call,&uid,&gid);
	if((r=window_client_create(
		request->device,ipcbus_kcall_bus(request->call),pid,tgid,uid,gid,
		ipcbus_kcall_role(request->call),request->call,&client
	))!=0)return r;
	window_reply_uint(request,"client",client->id);
	window_client_put(client);
	return 0;
}

static int window_method_close(window_request*request){
	window_client*client=request->client;
	/* Claim close before releasing the dispatcher's hold. */
	request->client=NULL;
	window_client_close_held(client);
	return 0;
}

/* ------------------------------------------------------------- dispatch */

static const window_method window_methods[]={
	{"Open",window_method_open,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	{"Close",window_method_close,WINDOW_METHOD_NO_LOCK},
	{"Caps",window_method_caps,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	{"PanelBrightness",window_method_panel_brightness,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	{"PanelPower",window_method_panel_power,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	{"Create",window_method_create,0},
	{"Buffer",window_method_buffer,0},
	{"RequestFrame",window_method_request_frame,0},
	{"CancelFrame",window_method_cancel_frame,0},
	{"AcknowledgeActivity",window_method_activity_ack,0},
	{"Destroy",window_method_destroy,0},
	{"Info",window_method_info,0},
	{"Move",window_method_move,0},
	{"Resize",window_method_resize,0},
	{"SetBorder",window_method_set_border,0},
	{"SetVisible",window_method_set_visible,0},
	{"SetSecureInput",window_method_set_secure_input,0},
	{"SetOpacity",window_method_set_opacity,0},
	{"SetSolid",window_method_set_solid,0},
	{"Restack",window_method_restack,0},
	{"Damage",window_method_damage,0},
	{"Present",window_method_present,0},
	{"CancelPresent",window_method_cancel_present,0},
	{"SelectWaveform",window_method_select_waveform,WINDOW_METHOD_OWNER|WINDOW_METHOD_WM},
	{"SetPowerProfile",window_method_set_power_profile,WINDOW_METHOD_OWNER|WINDOW_METHOD_WM},
	{"SetTitle",window_method_set_title,0},
	{"SetKeyboardFocusable",window_method_set_keyboard_focusable,0},
	{"SetGestureExclusion",window_method_set_gesture_exclusion,0},
	{"SetNavigation",window_method_set_navigation,0},
	{"CompleteBack",window_method_complete_back,0},
	{"KeepOpen",window_method_keep_open,0},
	{"SetDesktop",window_method_set_desktop,0},
	{"DesktopCreate", window_method_desktop_create, WINDOW_METHOD_WORKSPACE},
	{"DesktopDestroy", window_method_desktop_destroy, WINDOW_METHOD_WORKSPACE},
	{"DesktopGet", window_method_desktop_get, WINDOW_METHOD_WORKSPACE},
	{"DesktopActivate", window_method_desktop_activate, WINDOW_METHOD_WORKSPACE},
	{"Blit2dFill",window_method_blit2d_fill,0},
	{"Blit2dStatus",window_method_blit2d_status,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	{"BoCreate",window_method_bo_create,0},
	{"BoImport",window_method_bo_import,0},
	{"BoRelease",window_method_bo_release,0},
	{"Submit",window_method_gfx2d_submit,0},
	{"Check",window_method_gfx2d_check,0},
	{"Gfx2dInfo",window_method_gfx2d_info,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK},
	/* Wait pins the producer, then sleeps without serialising new submits. */
	{"Wait",window_method_gfx2d_wait,WINDOW_METHOD_NO_LOCK},
	{"BootLogo",window_method_boot_logo,
		WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK|WINDOW_METHOD_OWNER|WINDOW_METHOD_BOOTLOGO},
	{"ManagerClaim",window_method_manager_claim,WINDOW_METHOD_MANAGER},
	{"ManagerRelease",window_method_manager_release,WINDOW_METHOD_MANAGER},
	{"ManagerStatus",window_method_manager_status,WINDOW_METHOD_MANAGER},
	{"ManagerGestureRegions",window_method_manager_gesture_regions,WINDOW_METHOD_MANAGER},
	{"ManagerResolveGesture",window_method_manager_resolve_gesture,WINDOW_METHOD_MANAGER},
	{"ManagerBack",window_method_manager_back,WINDOW_METHOD_MANAGER},
	{"ManagerWindow",window_method_manager_window,WINDOW_METHOD_MANAGER},
	{"ManagerAction",window_method_manager_action,WINDOW_METHOD_MANAGER},
	{"ManagerTouchpad",window_method_manager_touchpad,WINDOW_METHOD_MANAGER},
	{"ManagerSnapshot",window_method_manager_snapshot,WINDOW_METHOD_MANAGER},
	{"ManagerCapture",window_method_manager_capture,WINDOW_METHOD_MANAGER},
	{"ValidateWindow",window_method_validate_window,WINDOW_METHOD_NO_CLIENT|WINDOW_METHOD_NO_LOCK|WINDOW_METHOD_OWNER},
	{"ClipboardSet",window_method_clipboard_set,WINDOW_METHOD_FOREGROUND},
	{"ClipboardQuery",window_method_clipboard_query,WINDOW_METHOD_FOREGROUND},
	{"ClipboardRead",window_method_clipboard_read,WINDOW_METHOD_FOREGROUND},
	{"AccessibilitySet",window_method_accessibility_set,0},
	{"AccessibilityClaim",window_method_accessibility_claim,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"AccessibilityRelease",window_method_accessibility_release,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"AccessibilityStatus",window_method_accessibility_status,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"AccessibilityWindow",window_method_accessibility_window,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"AccessibilityRead",window_method_accessibility_read,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"AccessibilityAction",window_method_accessibility_action,WINDOW_METHOD_OWNER|WINDOW_METHOD_ASSISTIVE},
	{"UiCheckpoint",window_method_ui_checkpoint,0},
	{"UiProbe",window_method_ui_probe,0},
};
_Static_assert(ARRAY_SIZE(window_methods)<=WINDOW_BUS_METHOD_MAX,"window method table");

typedef struct window_method_binding{
	window_device*device;
	const window_method*method;
}window_method_binding;

static bool window_manager_caller_matches(ipcbus_kcall*call,const window_client*client){
	pid_t tgid,sid;
	uid_t uid;
	gid_t gid;
	/* The kernel caller is already confined to the bus that opened the client. */
	if(!ipcbus_kcall_mm(call))return true;
	ipcbus_kcall_sender(call,NULL,&tgid,&sid);
	ipcbus_kcall_creds(call,&uid,&gid);
	return tgid==client->owner_tgid&&sid==client->owner_sid&&
		uid==client->owner_uid&&gid==client->owner_gid;
}

static bool window_peer_component(ipcbus_kcall*call,window_device*windowdev,
	const char*component){
	char display[16];
	int length=snprintf(display,sizeof(display),"%u",windowdev->index);
	return length>=0&&(size_t)length<sizeof(display)&&
		ipcbus_kcall_peer_display_component(
			call,"desktop-session",display,component
		);
}

static bool window_peer_unit(ipcbus_kcall *call, const char *unit)
{
	return ipcbus_kcall_peer_in_unit(call, unit);
}

static bool window_peer_app(ipcbus_kcall*call,window_device*windowdev){
	char display[16];
	int length=snprintf(display,sizeof(display),"%u",windowdev->index);
	return length>=0&&(size_t)length<sizeof(display)&&
		ipcbus_kcall_peer_display_app(call,"desktop-session",display);
}

/* The session's own parts: they reach any method that names no role. */
static bool window_peer_session(ipcbus_kcall*call,window_device*windowdev){
	return window_peer_component(call, windowdev, "wm") ||
	       window_peer_component(call, windowdev, "shell") ||
	       window_peer_unit(call, "portald") ||
	       window_peer_component(call, windowdev, "bootmenu") ||
	       window_peer_component(call, windowdev, "notification") ||
	       window_peer_component(call, windowdev, "assistive");
}

/* Whom a FOREGROUND method serves whether or not a window of theirs is focused. */
static bool window_peer_background(ipcbus_kcall*call,window_device*windowdev){
	uid_t uid=UINT_MAX;
	if(ipcbus_kcall_is_kernel(call))return ipcbus_kcall_is_window_internal(call);
	ipcbus_kcall_creds(call,&uid,NULL);
	return !uid||window_peer_session(call,windowdev);
}

static bool window_peer_allowed(ipcbus_kcall*call,window_device*windowdev,
	const window_method*method){
	if (ipcbus_kcall_is_kernel(call))
		return ipcbus_kcall_is_window_internal(call);
	uid_t uid=UINT_MAX;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(!uid)return true;
	if (method->flags & WINDOW_METHOD_WORKSPACE)
		return window_peer_component(call, windowdev, "shell") ||
		       window_peer_component(call, windowdev, "wm");
	if(method->flags&WINDOW_METHOD_WM)
		return window_peer_component(call,windowdev,"wm");
	if(method->flags&WINDOW_METHOD_ASSISTIVE)
		return window_peer_component(call,windowdev,"assistive");
	if(method->flags&WINDOW_METHOD_BOOTLOGO)
		return window_peer_component(call,windowdev,"bootmenu")||
			window_peer_component(call,windowdev,"shell");
	if(method->flags&WINDOW_METHOD_OWNER)return false;
	return window_peer_session(call, windowdev) ||
	       window_peer_app(call, windowdev);
}

static int window_bus_call(ipcbus_kcall*call,void*priv){
	window_method_binding*binding=priv;
	const window_method*method=binding->method;
	window_request request={
		.call=call,
		.args=ipcbus_kcall_request(call),
		.device=binding->device,
	};
	const void*data;
	size_t length;
	uint32_t id;
	bool locked=false;
	int r=0;
	if(!window_peer_allowed(call,request.device,method))return -EACCES;
	if(method->flags&WINDOW_METHOD_FOREGROUND)
		request.foreground_only=!window_peer_background(call,request.device);
	if (!window_device_registry_is_registered(request.device) &&
		strcmp(method->name, "Close"))
		return -ENODEV;
	if(!(method->flags&WINDOW_METHOD_NO_CLIENT)){
		if((r=window_arg_require(window_arg_u32(&request,"client",&id)))!=0)return -r;
		/* Only the bus that opened a client names it; to any other it is not there. */
		if(!(request.client=window_client_find(request.device,id,ipcbus_kcall_bus(call))))return -ENOENT;
		if(!window_client_called_by(request.client,call)){r=EPERM;goto out;}
		if((method->flags&WINDOW_METHOD_MANAGER)&&
			!window_manager_caller_matches(call,request.client)){r=EPERM;goto out;}
		if(!(method->flags&WINDOW_METHOD_NO_LOCK)){
			if((r=mutex_lock(&request.client->control_lock))!=0)goto out;
			locked=true;
		}
		if(!window_client_called_by(request.client,call)||request.client->closing){r=EPERM;goto release;}
	}
	r=method->fn(&request);
	/* An answer goes with a failure too: what the caller needs to try again. */
	if(request.replying){
		int sent;
		ipcbus_write_map_end(&request.reply);
		if((sent=ipcbus_writer_finish(&request.reply,&data,&length))==0)
			sent=ipcbus_kcall_reply_files(call,data,length,request.files,request.file_count);
		if(!r)r=sent;
	}
release:
	if(locked)mutex_unlock(&request.client->control_lock);
out:
	if(request.replying)ipcbus_writer_fini(&request.reply);
	if(request.client)window_client_put(request.client);
	return r?-r:0;
}

static int window_bus_outputs(ipcbus_kcall*call,void*priv){
	window_device*windowdev;
	ipcbus_writer writer;
	const void*data;
	size_t cursor=0,length;
	int r;
	(void)priv;
	if(!window_bus_display_consumer(call))return -EACCES;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"inventoryGeneration");
	ipcbus_write_int(&writer,(int64_t)display_inventory_generation());
	ipcbus_write_key(&writer,"outputs");
	ipcbus_write_array_begin(&writer);
	while((windowdev=window_device_acquire_next_output(&cursor))){
		display_record record={0};
		display_edid_snapshot snapshot={0};
		uint32_t dpi_x=0,dpi_y=0;
		uint64_t edid=0;
		display_device*display=windowdev->display?windowdev->display->data:NULL;
		if(!display||!display->endpoint||display_endpoint_record_get(display->endpoint,&record)){
			window_device_release_output(windowdev);
			continue;
		}
		if(display)display_get_dpi(windowdev->display,&dpi_x,&dpi_y);
		if(display_endpoint_edid_get(display->endpoint,&snapshot)==0&&snapshot.active){
			edid=UINT64_C(1469598103934665603);
			for(size_t byte=0;byte<snapshot.active_size;byte++)
				edid=(edid^snapshot.active[byte])*UINT64_C(1099511628211);
		}
		display_edid_snapshot_put(&snapshot);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"index");
		ipcbus_write_int(&writer,windowdev->index);
		ipcbus_write_key(&writer,"path");
		ipcbus_write_string(&writer,windowdev->path);
		ipcbus_write_key(&writer,"endpoint");
		ipcbus_write_int(&writer,(int64_t)record.id);
		ipcbus_write_key(&writer,"attachment");
		ipcbus_write_int(&writer,(int64_t)record.attachment);
		ipcbus_write_key(&writer,"outputGeneration");
		ipcbus_write_int(&writer,(int64_t)record.output_generation);
		ipcbus_write_key(&writer,"connectorKey");
		if(record.connector_key[0])ipcbus_write_string(&writer,record.connector_key);
		else ipcbus_write_null(&writer);
		ipcbus_write_key(&writer,"connector");
		if(record.connector_key[0])ipcbus_write_string(&writer,record.connector_key);
		else ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"stable");
		ipcbus_write_bool(&writer,record.connector_key[0]);
		ipcbus_write_key(&writer,"edid");
		ipcbus_write_int(&writer,(int64_t)edid);
		ipcbus_write_key(&writer,"dpi_x");
		ipcbus_write_int(&writer,(int64_t)dpi_x);
		ipcbus_write_key(&writer,"dpi_y");
		ipcbus_write_int(&writer,(int64_t)dpi_y);
		ipcbus_write_key(&writer, "role");
		switch (record.role) {
		case DISPLAY_ENDPOINT_ROLE_INTERNAL:
			ipcbus_write_string(&writer, "internal");
			break;
		case DISPLAY_ENDPOINT_ROLE_EXTERNAL:
			ipcbus_write_string(&writer, "external");
			break;
		case DISPLAY_ENDPOINT_ROLE_REAR:
			ipcbus_write_string(&writer, "rear");
			break;
		default:
			ipcbus_write_string(&writer, "unknown");
			break;
		}
		ipcbus_write_key(&writer, "scanout");
		switch (record.scanout) {
		case DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT:
			ipcbus_write_string(&writer, "independent");
			break;
		case DISPLAY_ENDPOINT_SCANOUT_MIRROR:
			ipcbus_write_string(&writer, "mirror");
			break;
		default:
			ipcbus_write_string(&writer, "unknown");
			break;
		}
		ipcbus_write_key(&writer,"connected");
		ipcbus_write_bool(&writer,record.connected);
		ipcbus_write_key(&writer,"enabled");
		ipcbus_write_bool(&writer,record.connected);
		{
			/*
			 * The output's own generation, not its primary layer's: each new mode or
			 * rotation advances it. The rotation and the logical size it has already
			 * turned come from the same read; sessions lay out by them.
			 */
			display_geometry_snapshot geometry={0};
			bool sized=!display_get_geometry_snapshot(windowdev->display,&geometry);
			uint64_t generation=geometry.scanout.generation;
			if(!sized)(void)display_get_generation(windowdev->display,&generation);
			ipcbus_write_key(&writer,"generation");
			ipcbus_write_int(&writer,(int64_t)MIN(generation,(uint64_t)INT64_MAX));
			if(sized){
				ipcbus_write_key(&writer,"rotation");
				ipcbus_write_int(&writer,(int64_t)geometry.rotation);
				ipcbus_write_key(&writer,"width");
				ipcbus_write_int(&writer,(int64_t)geometry.logical_width);
				ipcbus_write_key(&writer,"height");
				ipcbus_write_int(&writer,(int64_t)geometry.logical_height);
			}
		}
		/* The output object's identity: a reused index has a new serial. */
		ipcbus_write_key(&writer,"serial");
		ipcbus_write_int(&writer,(int64_t)MIN(windowdev->serial,(uint64_t)INT64_MAX));
		ipcbus_write_map_end(&writer);
		window_device_release_output(windowdev);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if((r=ipcbus_writer_finish(&writer,&data,&length))==0)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return r?-r:0;
}

static window_method_binding*window_bus_bindings(window_device*windowdev){
	window_method_binding*bindings=calloc(ARRAY_SIZE(window_methods),sizeof(*bindings));
	if(!bindings)return NULL;
	for(size_t index=0;index<ARRAY_SIZE(window_methods);index++)
		bindings[index]=(window_method_binding){.device=windowdev,.method=&window_methods[index]};
	return bindings;
}

static int window_bus_endpoint_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*private
){
	window_device*windowdev=private;
	display_device*display;
	display_record record;
	int r;
	if(unlikely(!windowdev))return ENODEV;
	if((r=mutex_lock_uninterruptible(&windowdev->endpoint_lifetime_lock))!=0)return r;
	if((r=mutex_lock_uninterruptible(&windowdev->lock))!=0){
		mutex_unlock(&windowdev->endpoint_lifetime_lock);
		return r;
	}
	if(windowdev&&windowdev->endpoint_read_hook)
		windowdev->endpoint_read_hook(windowdev,windowdev->endpoint_read_hook_data);
	if(read&&!read->kernel&&!window_device_bus_owned(windowdev,read->bus)){
		r=EACCES;
		goto out;
	}
	if(!windowdev->display){r=ENODEV;goto out;}
	if(!(display=display_from_device(windowdev->display))||!display->endpoint){r=ENODEV;goto out;}
	if((r=display_endpoint_record_get(display->endpoint,&record))!=0)goto out;
	if(!record.id){r=ENODEV;goto out;}
	if(record.id>INT64_MAX){r=EOVERFLOW;goto out;}
	r=ipcbus_write_int(w,(int64_t)record.id);
out:
	mutex_unlock(&windowdev->lock);
	mutex_unlock(&windowdev->endpoint_lifetime_lock);
	return r;
}

static int window_bus_endpoint_property(window_device*windowdev){
	display_device*display;
	display_record record;
	int r;
	if(unlikely(!windowdev||!windowdev->display))RET(ENODEV);
	if(!(display=display_from_device(windowdev->display))||!display->endpoint)RET(ENODEV);
	if((r=display_endpoint_record_get(display->endpoint,&record))!=0)return r;
	if(!record.id)return ENODEV;
	if(record.id>INT64_MAX)return EOVERFLOW;
	return ipcbus_kproperty_create_lazy_per_caller(windowdev->path,"DisplayEndpointId",
		IPCBUS_PROP_READONLY,0440,NULL,window_bus_endpoint_read,windowdev,
		&windowdev->display_endpoint_id);
}

int window_bus_register(window_device*windowdev){
	window_method_binding*bindings;
	int r;
	if(unlikely(!windowdev))RET(EINVAL);
	if(!(bindings=window_bus_bindings(windowdev)))RET(ENOMEM);
	windowdev->method_bindings=bindings;
	if((r=window_bus_endpoint_property(windowdev))!=0){
		window_bus_unregister(windowdev);
		return r;
	}
	if((r=ipcbus_kchannel_create_mode(windowdev->path,"Events",0600,&windowdev->events))!=0){
		window_bus_unregister(windowdev);
		return r;
	}
	if((r=ipcbus_kchannel_set_perm(windowdev->events,0,WINDOW_GUI_CLIENT_GID,
		WINDOW_BUS_EVENT_MODE,NULL,0))!=0){
		window_bus_unregister(windowdev);
		return r;
	}
	r=ipcbus_kproperty_create_lazy(windowdev->path,"InputModes",
		IPCBUS_PROP_READONLY,0440,NULL,window_device_input_modes_read,
		windowdev,&windowdev->input_modes);
	if(r){
		window_bus_unregister(windowdev);
		return r;
	}
	for(size_t index=0;index<ARRAY_SIZE(window_methods);index++){
		ipcbus_kmethod*method;
		bool owner=window_methods[index].flags&WINDOW_METHOD_OWNER;
		gid_t gid=owner?0:WINDOW_GUI_CLIENT_GID;
		uint32_t mode=owner?WINDOW_BUS_OWNER_MODE:WINDOW_BUS_MODE;
		if((r=ipcbus_kmethod_create_group(windowdev->path,
			window_methods[index].name,0,gid,mode,
			window_bus_call,&bindings[index],&method
		))!=0)break;
		windowdev->methods[windowdev->method_count++]=method;
	}
	if(!r)r=window_gfx2d_register(windowdev);
	if(r){
		window_bus_unregister(windowdev);
		return r;
	}
	return 0;
}

void window_bus_unregister(window_device*windowdev){
	if(unlikely(!windowdev))return;
	/* Each waits for the calls running in it, which may still use the output. */
	while(windowdev->method_count)ipcbus_kmethod_destroy(windowdev->methods[--windowdev->method_count]);
	window_gfx2d_unregister(windowdev);
	if(windowdev->events){
		ipcbus_kchannel_destroy(windowdev->events);
		windowdev->events=NULL;
	}
	if(windowdev->display_endpoint_id){
		ipcbus_kproperty_destroy(windowdev->display_endpoint_id);
		windowdev->display_endpoint_id=NULL;
	}
	if(windowdev->input_modes){
		ipcbus_kproperty_destroy(windowdev->input_modes);
		windowdev->input_modes=NULL;
	}
	free(windowdev->method_bindings);
	windowdev->method_bindings=NULL;
}

static ipcbus_kchannel*window_outputs_changed;

void window_bus_outputs_changed(void){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	if(!window_outputs_changed)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"inventoryGeneration");
	ipcbus_write_int(&writer,(int64_t)display_inventory_generation());
	ipcbus_write_map_end(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length))
		(void)ipcbus_kchannel_send(window_outputs_changed,data,length);
	ipcbus_writer_fini(&writer);
}

int window_bus_init(void){
	ipcbus_kmethod*method=NULL;
	int r=ipcbus_kchannel_create(WINDOW_BUS_ROOT,"OutputsChanged",&window_outputs_changed);
	if(r)return r;
	r=ipcbus_kchannel_set_perm(window_outputs_changed,0,WINDOW_GUI_CLIENT_GID,
		WINDOW_BUS_ROOT_EVENT_MODE,NULL,0);
	if(r){
		ipcbus_kchannel_destroy(window_outputs_changed);
		window_outputs_changed=NULL;
		return r;
	}
	r=ipcbus_kmethod_create_group(WINDOW_BUS_ROOT,"Outputs",0,0,0700,
		window_bus_outputs,NULL,&method);
	if(!r)r=ipcbus_kmethod_set_perm(method,0,WINDOW_GUI_CLIENT_GID,
		WINDOW_BUS_ROOT_MODE,NULL,0);
	if(r){
		if(method)ipcbus_kmethod_destroy(method);
		ipcbus_kchannel_destroy(window_outputs_changed);
		window_outputs_changed=NULL;
	}
	return r;
}
