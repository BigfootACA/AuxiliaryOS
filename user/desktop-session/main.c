/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include"saved-state.h"
#include<gui/app-registry.h>
#include"../desktopd/activity-internal.h"
#include<aux-boot-trace.h>
#include<aux-log.h>
#include<gui/image-protocol.h>
#include<gui/app-registry.h>
#include<gui/session.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<gui/wm-protocol.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<ipcbus.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<sys/pidfd.h>

#define DESKTOP_SESSION_ERROR "org.auxiliaryos.session.Error."

static volatile sig_atomic_t desktop_session_received_signal;
static desktop_activity_wm_cache desktop_session_wm_cache={
	.bus=-1,.activity_watch=-1,.scene_watch=-1
};
static int desktop_session_main_bus=-1;
static desktop_saved_state_store desktop_session_saved_state={
	.bus=-1,.methods={-1,-1,-1,-1}
};

static void desktop_session_signal_handler(int signal_number){
	desktop_session_received_signal=signal_number;
}

static pid_t desktop_session_posix_spawn(
	void*opaque,const char*path,char*const argv[],
	enum desktop_session_service_id service_id
){
	pid_t child;
	int saved,status;
	(void)opaque;
	child=fork();
	if(child<0)return -1;
	if(!child){
		const char*accessibility_log=getenv("AUX_ACCESSIBILITY_LOG");
		const char*session_unit=getenv("AUX_DESKTOP_SESSION_UNIT");
		/* The session's own bus: a program that finds it named takes itself for the service. */
		if(setpgid(0,0)<0||unsetenv("ESYSMGR_BUS_FD")<0)_exit(127);
		if(desktop_session_service_is_accessibility(service_id)){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0)
				_exit(127);
			if(accessibility_log&&accessibility_log[0]){
				int output=open(accessibility_log,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
				if(output<0||dup2(output,STDOUT_FILENO)<0||dup2(output,STDERR_FILENO)<0)
					_exit(127);
				close(output);
			}
		}else if(service_id==DESKTOP_SESSION_SERVICE_BOOTMENU){
			gid_t group=900;
			if(setgroups(1,&group)<0||setresgid(group,group,group)<0)_exit(127);
		}else if((service_id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER||
			service_id==DESKTOP_SESSION_SERVICE_SHELL)&&
			prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
				session_unit&&session_unit[0]?session_unit:"desktop-session",0,0)<0)
			_exit(127);
		execv(path,argv);
		_exit(127);
	}
	while(setpgid(child,child)<0){
		if(errno==EINTR)continue;
		if(errno==EACCES||errno==ESRCH)break;
		saved=errno;
		(void)kill(child,SIGKILL);
		while(waitpid(child,&status,0)<0&&errno==EINTR){
		}
		errno=saved;
		return -1;
	}
	return child;
}

static pid_t desktop_session_posix_wait(
	void*opaque,pid_t pid,int*status,int options
){
	(void)opaque;
	return waitpid(pid,status,options);
}

static int desktop_session_posix_signal_group(
	void*opaque,pid_t leader,int signal_number
){
	(void)opaque;
	if(leader<=0){errno=EINVAL;return -1;}
	return kill(-leader,signal_number);
}

static int desktop_session_posix_now(void*opaque,uint64_t*value){
	struct timespec time;
	(void)opaque;
	if(!value||clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	if(time.tv_sec<0||(uint64_t)time.tv_sec>UINT64_MAX/1000){errno=EOVERFLOW;return -1;}
	*value=(uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
	return 0;
}

static int desktop_session_posix_sleep(void*opaque,unsigned milliseconds){
	struct timespec request,remaining;
	(void)opaque;
	request=(struct timespec){
		.tv_sec=(time_t)(milliseconds/1000),
		.tv_nsec=(int64_t)(milliseconds%1000)*1000000,
	};
	while(nanosleep(&request,&remaining)<0){
		if(errno!=EINTR)return -1;
		request=remaining;
	}
	return 0;
}

static bool desktop_session_authorized(int bus,const ipcbus_message*message,
	ipcbus_call*call,const char*component){
	if(message&&(message->uid==0||message->uid==geteuid()))return true;
	if(!message||!component||!ipcbus_peer_component(bus,message,
		"desktop-session",component)){
		(void)ipcbus_reply_error(call,-EACCES,DESKTOP_SESSION_ERROR "AccessDenied",strerror(EACCES));
		return false;
	}
	return true;
}

/* Only the session's user may change its lifecycle. */
static int32_t desktop_session_on_logout(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus,(void)userdata;
	if(!desktop_session_authorized(bus,message,call,"shell"))return -EACCES;
	desktop_session_received_signal=SIGTERM;
	return 0;
}

static int32_t desktop_session_bus_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
	case EACCES:case EPERM:name=DESKTOP_SESSION_ERROR "AccessDenied";break;
	case ENOENT:name=DESKTOP_SESSION_ERROR "NotFound";break;
	case ESTALE:name=DESKTOP_SESSION_ERROR "StaleRevision";break;
	case ECANCELED:name=DESKTOP_SESSION_ERROR "Canceled";break;
	default:name=DESKTOP_SESSION_ERROR "InvalidRequest";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

static bool desktop_session_bus_authorized(const ipcbus_message*message){
	return message&&(!message->uid||message->uid==geteuid());
}

static pid_t desktop_session_bus_owner(const ipcbus_message*message){
	return message&&message->tgid>0?message->tgid:0;
}

static uint64_t desktop_session_bus_id(const ipcbus_message*message){
	return message&&message->bus?message->bus:0;
}

static int desktop_session_window_geometry(
	desktop_session*session,uint32_t display,uint32_t handle,
	desktop_multimon_rect*pixel_rect
){
	static struct wm_window_info windows[64];
	size_t count=0;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	const desktop_session_display*entry;
	if(!session||!pixel_rect){errno=EINVAL;return -1;}
	entry=NULL;
	for(size_t index=0;index<session->options->display_count;index++)
		if(session->options->displays[index].id==display){entry=&session->options->displays[index];break;}
	if(!entry||gui_wm_client_path(entry->transport_index,path,sizeof(path))<0)return -1;
	if(gui_wm_client_scene_tasks(path,windows,sizeof(windows)/sizeof(windows[0]),&count)<0)return -1;
	for(size_t index=0;index<count&&index<sizeof(windows)/sizeof(windows[0]);index++)
		if(windows[index].id==handle){
			*pixel_rect=(desktop_multimon_rect){
				.x=windows[index].x,.y=windows[index].y,
				.width=windows[index].width,.height=windows[index].height,
			};
			if(!pixel_rect->width||!pixel_rect->height){errno=EPROTO;return -1;}
			return 0;
		}
	errno=ENOENT;
	return -1;
}

/* The kernel closes a window client when its IPCBUS owner hangs up. Reconcile
 * the manager list so a live process that merely closes its bus is released. */
size_t desktop_session_release_disconnected_windows(desktop_session*session){
	size_t released=0;
	if(!session||!session->options)return 0;
	for(size_t index=session->multimon.window_count;index;index--){
		desktop_multimon_window window=session->multimon.windows[index-1U];
		const desktop_session_display*display=NULL;
		static struct wm_window_info listed[64];
		size_t count=0;
		char path[DESKTOP_SESSION_WM_PATH_MAX];
		bool found=false;
		for(size_t output=0;output<session->options->display_count;output++)
			if(session->options->displays[output].id==window.display){
				display=&session->options->displays[output];break;
			}
		if(!display||!display->present||gui_wm_client_path(
			display->transport_index,path,sizeof(path))<0)continue;
		if(gui_wm_client_scene_tasks(path,listed,sizeof(listed)/sizeof(listed[0]),&count)<0)continue;
		for(size_t listed_index=0;listed_index<count&&listed_index<sizeof(listed)/sizeof(listed[0]);listed_index++)
			if(listed[listed_index].id==window.handle){found=true;break;}
		if(!found&&desktop_multimon_release_owner(&session->multimon,window.owner_bus))
			released++;
	}
	return released;
}

static void desktop_session_owner_watch_remove(
	desktop_session*session,size_t index
){
	if(!session||index>=session->owner_watch_count)return;
	if(session->owner_watches[index].handle>=0)
		(void)ipcbus_close(session->owner_watches[index].handle);
	session->owner_watches[index]=session->owner_watches[--session->owner_watch_count];
}

static void desktop_session_owner_hangup(
	int bus,int subscription,const ipcbus_message*message,void*userdata
);

static int desktop_session_owner_watch_add(
	desktop_session*session,uint32_t window,uint64_t owner_bus,
	const char*path,const char*name
){
	desktop_session_owner_watch*watch;
	int handle;
	if(!session||!path||!name||desktop_session_main_bus<0||
		session->owner_watch_count>=DESKTOP_MULTIMON_MAX_WINDOWS){errno=ENOSPC;return -1;}
	if((handle=ipcbus_watch_method(
		desktop_session_main_bus,path,name,desktop_session_owner_hangup,session
	))<0)return -1;
	watch=&session->owner_watches[session->owner_watch_count++];
	*watch=(desktop_session_owner_watch){.window=window,.owner_bus=owner_bus,.handle=handle};
	strncpy(watch->path,path,sizeof(watch->path)-1U);
	strncpy(watch->name,name,sizeof(watch->name)-1U);
	return 0;
}

void desktop_session_owner_watches_destroy(desktop_session*session){
	if(!session)return;
	while(session->owner_watch_count)
		desktop_session_owner_watch_remove(session,session->owner_watch_count-1U);
}

static void desktop_session_owner_hangup(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	(void)bus;(void)subscription;
	if(!session||!message||message->type!=IPCBUS_MSG_HANGUP||!message->path||!message->name)return;
	for(size_t index=session->owner_watch_count;index;index--){
		desktop_session_owner_watch*watch=&session->owner_watches[index-1U];
		if(strcmp(watch->path,message->path)||strcmp(watch->name,message->name))continue;
		uint64_t owner_bus=watch->owner_bus;
		for(size_t remove=session->owner_watch_count;remove;remove--)
			if(session->owner_watches[remove-1U].owner_bus==owner_bus)
				desktop_session_owner_watch_remove(session,remove-1U);
		(void)desktop_multimon_release_owner(&session->multimon,owner_bus);
		(void)desktop_session_publish_multimon(session);
		break;
	}
}

static int desktop_session_bus_rect(
	const ipcbus_message*message,const char*key,desktop_multimon_rect*rect
){
	ipcbus_view value;
	int64_t number;
	if(!message||!rect){errno=EINVAL;return -1;}
	value=ipcbus_view_get(message->value,key);
	if(!value.at){*rect=(desktop_multimon_rect){0};return 0;}
	if(!ipcbus_view_int(ipcbus_view_get(value,"x"),&number))return errno=EINVAL,-1;
	rect->x=number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"y"),&number))return errno=EINVAL,-1;
	rect->y=number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"width"),&number)||number<=0||number>UINT32_MAX)return errno=EINVAL,-1;
	rect->width=(uint32_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"height"),&number)||number<=0||number>UINT32_MAX)return errno=EINVAL,-1;
	rect->height=(uint32_t)number;
	return 0;
}

static int desktop_session_bus_u32(
	const ipcbus_message*message,const char*key,uint32_t maximum,uint32_t*value
){
	int64_t number;
	if(!message||!value||!ipcbus_view_int(ipcbus_view_get(message->value,key),&number)||
		number<0||(uint64_t)number>maximum){errno=EINVAL;return -1;}
	*value=(uint32_t)number;
	return 0;
}

static int desktop_session_bus_u64(
	const ipcbus_message*message,const char*key,uint64_t*value,bool optional
){
	int64_t number;
	ipcbus_view field;
	if(!message||!value){errno=EINVAL;return -1;}
	field=ipcbus_view_get(message->value,key);
	if(!field.at&&optional){*value=0;return 0;}
	if(!ipcbus_view_int(field,&number)||number<0){errno=EINVAL;return -1;}
	*value=(uint64_t)number;
	return 0;
}

static int32_t desktop_session_bus_reply_window(
	ipcbus_call*call,const desktop_multimon_window*window,uint64_t revision
){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,window->id);
	ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,window->display);
	ipcbus_write_key(&writer,"workspace");ipcbus_write_int(&writer,window->workspace);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,window->generation);
	ipcbus_write_key(&writer,"parked");ipcbus_write_bool(&writer,window->parked);
	ipcbus_write_key(&writer,"capability");ipcbus_write_int(&writer,window->capability);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)revision);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t desktop_session_on_register_window(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	uint32_t window,handle,display,workspace;
	uint64_t owner_bus,capability;
	desktop_multimon_window state;
	desktop_multimon_rect pixel_rect;
	char lease_name[32];
	(void)bus;
	if(!desktop_session_bus_authorized(message))return desktop_session_bus_error(call,EACCES);
	owner_bus=desktop_session_bus_id(message);
	if(!owner_bus)return desktop_session_bus_error(call,EACCES);
	if(!session||!session->options||desktop_session_bus_u32(message,"window",UINT32_MAX,&window)<0||
		desktop_session_bus_u32(message,"handle",UINT32_MAX,&handle)<0||
		desktop_session_bus_u32(message,"display",UINT32_MAX-1U,&display)<0||
		desktop_session_bus_u32(message,"workspace",DESKTOP_MULTIMON_MAX_WORKSPACES-1U,&workspace)<0)
		return desktop_session_bus_error(call,EINVAL);
	if(handle!=window)return desktop_session_bus_error(call,EINVAL);
	if(desktop_session_validate_window_lease(session,display,handle,
		desktop_session_bus_owner(message),lease_name,sizeof(lease_name))<0)
		return desktop_session_bus_error(call,errno);
	if(desktop_session_window_geometry(session,display,handle,&pixel_rect)<0)
		return desktop_session_bus_error(call,ENOTSUP);
	if(desktop_multimon_register_window_connection_rect(
		&session->multimon,window,handle,display,workspace,
		desktop_session_bus_owner(message),owner_bus,0,&pixel_rect,NULL
	)<0)
		return desktop_session_bus_error(call,errno);
	if(desktop_multimon_window_capability(&session->multimon,window,owner_bus,&capability)<0)
		return desktop_session_bus_error(call,errno);
	{
		char path[DESKTOP_SESSION_WM_PATH_MAX];
		char lease_path[DESKTOP_SESSION_WM_PATH_MAX];
		const desktop_session_display*entry=NULL;
		for(size_t index=0;index<session->options->display_count;index++)
			if(session->options->displays[index].id==display){entry=&session->options->displays[index];break;}
		if(!entry||gui_wm_client_path(entry->transport_index,path,sizeof(path))<0||
			gui_window_output_path(entry->transport_index,lease_path,sizeof(lease_path))<0||
			desktop_session_owner_watch_add(session,window,owner_bus,lease_path,lease_name)<0){
			int saved=errno;
			(void)desktop_multimon_unregister_window_connection(&session->multimon,window,owner_bus,
				capability);
			errno=saved;
			return desktop_session_bus_error(call,errno);
		}
	}
	(void)desktop_session_publish_multimon(session);
	if(desktop_multimon_get_window(&session->multimon,window,&state)<0){
		int saved=errno;
		(void)desktop_multimon_unregister_window_connection(
			&session->multimon,window,owner_bus,capability
		);
		errno=saved;
		return desktop_session_bus_error(call,errno);
	}
	return desktop_session_bus_reply_window(call,&state,session->multimon.revision);
}

static int32_t desktop_session_on_unregister_window(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	uint32_t window;
	uint64_t capability,owner_bus;
	(void)bus;
	if(!desktop_session_bus_authorized(message))return desktop_session_bus_error(call,EACCES);
	owner_bus=desktop_session_bus_id(message);
	if(!owner_bus||!session||desktop_session_bus_u32(message,"window",UINT32_MAX,&window)<0||
		desktop_session_bus_u64(message,"capability",&capability,false)<0)
		return desktop_session_bus_error(call,EINVAL);
	if(desktop_multimon_unregister_window_connection(
		&session->multimon,window,owner_bus,capability
	)<0)return desktop_session_bus_error(call,errno);
	for(size_t index=session->owner_watch_count;index;index--)
		if(session->owner_watches[index-1U].window==window)
		for(size_t remove=session->owner_watch_count;remove;remove--)
			if(session->owner_watches[remove-1U].owner_bus==owner_bus)
				desktop_session_owner_watch_remove(session,remove-1U);
	(void)desktop_session_publish_multimon(session);
	return 0;
}

static int32_t desktop_session_on_move_window_prepare(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	desktop_multimon_move move;
	desktop_multimon_window state;
	ipcbus_writer writer;
	uint32_t window,display,workspace;
	uint64_t revision,owner_bus,capability,now_ms;
	desktop_multimon_rect target_rect;
	int result;
	(void)bus;
	if(!desktop_session_bus_authorized(message))return desktop_session_bus_error(call,EACCES);
	owner_bus=desktop_session_bus_id(message);
	if(!session||desktop_session_bus_u32(message,"window",UINT32_MAX,&window)<0||
		desktop_session_bus_u32(message,"display",UINT32_MAX-1U,&display)<0||
		desktop_session_bus_u32(message,"workspace",DESKTOP_MULTIMON_MAX_WORKSPACES-1U,&workspace)<0||
		desktop_session_bus_u64(message,"revision",&revision,false)<0||
		desktop_session_bus_u64(message,"capability",&capability,false)<0||
		desktop_session_bus_rect(message,"rect",&target_rect)<0||!owner_bus||
		desktop_session_posix_now(NULL,&now_ms)<0)
		return desktop_session_bus_error(call,EINVAL);
	if(desktop_multimon_prepare_move_connection(
		&session->multimon,window,display,workspace,
		target_rect.width?&target_rect:NULL,revision,desktop_session_bus_owner(message),
		owner_bus,capability,now_ms,&move
	)<0)return desktop_session_bus_error(call,errno);
	if(desktop_multimon_get_window(&session->multimon,window,&state)<0){
		int saved=errno;
		(void)desktop_multimon_abort_move_connection(&session->multimon,&move,owner_bus,capability);
		errno=saved;
		return desktop_session_bus_error(call,errno);
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"token");ipcbus_write_int(&writer,(int64_t)move.token);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)move.revision);
	ipcbus_write_key(&writer,"window");ipcbus_write_int(&writer,state.id);
	ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,state.display);
	ipcbus_write_key(&writer,"workspace");ipcbus_write_int(&writer,state.workspace);
	ipcbus_write_key(&writer,"status");ipcbus_write_int(&writer,move.operation);
	ipcbus_write_key(&writer,"owner");ipcbus_write_int(&writer,(int64_t)move.owner_bus);
	ipcbus_write_key(&writer,"expiresAt");ipcbus_write_int(&writer,(int64_t)move.expires_at);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,move.error);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	if(result<0){
		int saved=errno;
		(void)desktop_multimon_abort_move_connection(&session->multimon,&move,owner_bus,capability);
		errno=saved;
	}
	return result<0?-errno:0;
}

static int32_t desktop_session_on_move_window_commit(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	desktop_multimon_move move={0};
	desktop_multimon_window state;
	uint64_t token,capability,owner_bus;
	(void)bus;
	owner_bus=desktop_session_bus_id(message);
	if(!desktop_session_bus_authorized(message)||!owner_bus||
		desktop_session_bus_u64(message,"token",&token,false)<0||
		desktop_session_bus_u64(message,"capability",&capability,false)<0)
		return desktop_session_bus_error(call,desktop_session_bus_authorized(message)?EINVAL:EACCES);
	move.token=token,move.active=true;
	if(!session||desktop_multimon_commit_move_connection(
		&session->multimon,&move,owner_bus,capability
	)<0)
		return desktop_session_bus_error(call,errno);
	(void)desktop_session_publish_multimon(session);
	if(desktop_multimon_get_window(&session->multimon,move.window_id,&state)<0)
		return desktop_session_bus_error(call,errno);
	return desktop_session_bus_reply_window(call,&state,session->multimon.revision);
}

static int32_t desktop_session_on_move_window_abort(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	desktop_multimon_move move={0};
	uint64_t token,capability,owner_bus;
	(void)bus;
	owner_bus=desktop_session_bus_id(message);
	if(!desktop_session_bus_authorized(message)||!owner_bus||
		desktop_session_bus_u64(message,"token",&token,false)<0||
		desktop_session_bus_u64(message,"capability",&capability,false)<0)
		return desktop_session_bus_error(call,desktop_session_bus_authorized(message)?EINVAL:EACCES);
	move.token=token,move.active=true;
	if(!session||desktop_multimon_abort_move_connection(
		&session->multimon,&move,owner_bus,capability
	)<0)
		return desktop_session_bus_error(call,errno);
	(void)desktop_session_publish_multimon(session);
	return 0;
}

static int32_t desktop_session_on_move_window_status(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	desktop_multimon_move move={0};
	ipcbus_writer writer;
	uint64_t token,capability,owner_bus;
	int result;
	(void)bus;
	owner_bus=desktop_session_bus_id(message);
	if(!desktop_session_bus_authorized(message)||!owner_bus||
		desktop_session_bus_u64(message,"token",&token,false)<0||
		desktop_session_bus_u64(message,"capability",&capability,false)<0||
	!session||desktop_multimon_get_move_connection(
		&session->multimon,token,owner_bus,capability,&move
	)<0)return desktop_session_bus_error(call,desktop_session_bus_authorized(message)?errno:EACCES);
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"token");ipcbus_write_int(&writer,(int64_t)move.token);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)move.revision);
	ipcbus_write_key(&writer,"owner");ipcbus_write_int(&writer,(int64_t)move.owner_bus);
	ipcbus_write_key(&writer,"status");ipcbus_write_int(&writer,move.operation);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,move.error);
	ipcbus_write_key(&writer,"expiresAt");ipcbus_write_int(&writer,(int64_t)move.expires_at);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t desktop_session_on_workspace(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	desktop_session*session=userdata;
	ipcbus_writer writer;
	uint32_t display,workspace;
	uint64_t expected,revision;
	int result;
	(void)bus;
	if(!desktop_session_bus_authorized(message))return desktop_session_bus_error(call,EACCES);
	if(!session||desktop_session_bus_u32(message,"display",UINT32_MAX-1U,&display)<0||
		desktop_session_bus_u32(message,"workspace",DESKTOP_MULTIMON_MAX_WORKSPACES-1U,&workspace)<0||
		desktop_session_bus_u64(message,"revision",&expected,true)<0||
		desktop_multimon_set_workspace(&session->multimon,display,workspace,expected,&revision)<0)
		return desktop_session_bus_error(call,errno);
	(void)desktop_session_publish_multimon(session);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,display);
	ipcbus_write_key(&writer,"workspace");ipcbus_write_int(&writer,workspace);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)revision);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static volatile sig_atomic_t desktop_session_menu_continued;
static int desktop_session_shown_property=-1;
static gui_activity_catalog desktop_session_catalog;
static gui_activity_session*desktop_session_activity;
static struct desktop_activity_bus desktop_session_activity_bus;
static int desktop_session_identity_bus=-1;
static int desktop_session_topology_property=-1;
static int desktop_session_windows_property=-1;
static int desktop_session_state_channel=-1;

static void desktop_session_write_rect(
	ipcbus_writer*writer,const char*key,const desktop_multimon_rect*rect
){
	ipcbus_write_key(writer,key);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"x");ipcbus_write_int(writer,rect->x);
	ipcbus_write_key(writer,"y");ipcbus_write_int(writer,rect->y);
	ipcbus_write_key(writer,"width");ipcbus_write_int(writer,rect->width);
	ipcbus_write_key(writer,"height");ipcbus_write_int(writer,rect->height);
	ipcbus_write_map_end(writer);
}

static void desktop_session_write_topology(
	ipcbus_writer*writer,const desktop_multimon*model
){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"revision");ipcbus_write_int(writer,(int64_t)model->revision);
	ipcbus_write_key(writer,"displays");ipcbus_write_array_begin(writer);
	for(size_t index=0;index<model->display_count;index++){
		const desktop_multimon_display*display=&model->displays[index];
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"id");ipcbus_write_int(writer,display->id);
		ipcbus_write_key(writer,"key");ipcbus_write_string(writer,display->key);
		ipcbus_write_key(writer,"transportIndex");ipcbus_write_int(writer,display->transport_index);
		ipcbus_write_key(writer,"generation");ipcbus_write_int(writer,display->generation);
		ipcbus_write_key(writer,"present");ipcbus_write_bool(writer,display->present);
		ipcbus_write_key(writer,"workspace");ipcbus_write_int(writer,display->active_workspace);
		ipcbus_write_key(writer,"workspaceCount");ipcbus_write_int(writer,display->workspace_count);
		desktop_session_write_rect(writer,"geometry",&display->geometry);
		desktop_session_write_rect(writer,"workarea",&display->workarea);
		ipcbus_write_key(writer,"logicalDpi");ipcbus_write_int(writer,display->logical_dpi);
		ipcbus_write_key(writer,"physicalDpi");ipcbus_write_int(writer,display->physical_dpi);
		ipcbus_write_key(writer,"uiScale");ipcbus_write_int(writer,display->ui_scale_milli);
		ipcbus_write_key(writer,"fontScale");ipcbus_write_int(writer,display->font_scale_milli);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
}

static void desktop_session_write_windows(
	ipcbus_writer*writer,const desktop_multimon*model
){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"revision");ipcbus_write_int(writer,(int64_t)model->revision);
	ipcbus_write_key(writer,"windows");ipcbus_write_array_begin(writer);
	for(size_t index=0;index<model->window_count;index++){
		const desktop_multimon_window*window=&model->windows[index];
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"window");ipcbus_write_int(writer,window->id);
		ipcbus_write_key(writer,"handle");ipcbus_write_int(writer,window->handle);
		ipcbus_write_key(writer,"display");ipcbus_write_int(writer,window->display);
		ipcbus_write_key(writer,"workspace");ipcbus_write_int(writer,window->workspace);
		ipcbus_write_key(writer,"generation");ipcbus_write_int(writer,window->generation);
		ipcbus_write_key(writer,"parked");ipcbus_write_bool(writer,window->parked);
		ipcbus_write_key(writer,"placeholder");ipcbus_write_bool(writer,window->placeholder);
		ipcbus_write_key(writer,"migration");ipcbus_write_int(writer,window->migration);
		ipcbus_write_key(writer,"focusedSeats");ipcbus_write_int(writer,window->focused_seats);
		ipcbus_write_key(writer,"inputSeats");ipcbus_write_int(writer,window->input_seats);
		desktop_session_write_rect(writer,"logicalRect",&window->logical_rect);
		desktop_session_write_rect(writer,"pixelRect",&window->pixel_rect);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
}

int desktop_session_publish_multimon(desktop_session*session){
	ipcbus_writer topology,windows;
	ipcbus_value*event;
	int result=0;
	if(!session)return -EINVAL;
	if(desktop_session_topology_property>=0){
		ipcbus_writer_init(&topology,NULL,0);
		desktop_session_write_topology(&topology,&session->multimon);
		if(topology.error)result=-topology.error;
		else if(ipcbus_property_set_writer(desktop_session_topology_property,&topology)<0)result=-errno;
		ipcbus_writer_fini(&topology);
	}
	if(desktop_session_windows_property>=0){
		ipcbus_writer_init(&windows,NULL,0);
		desktop_session_write_windows(&windows,&session->multimon);
		if(windows.error)result=result?:-windows.error;
		else if(ipcbus_property_set_writer(desktop_session_windows_property,&windows)<0)result=result?:-errno;
		ipcbus_writer_fini(&windows);
	}
	if(desktop_session_state_channel>=0&&
		(event=ipcbus_value_map())){
		if(ipcbus_value_set(event,"revision",ipcbus_value_int((int64_t)session->multimon.revision))<0||
			ipcbus_value_set(event,"topology",ipcbus_value_bool(true))<0||
			ipcbus_value_set(event,"windows",ipcbus_value_bool(true))<0)
			ipcbus_value_free(event);
		else{
			(void)ipcbus_send_channel(desktop_session_state_channel,event);
			ipcbus_value_free(event);
		}
	}
	return result;
}

#ifdef CONFIG_SELFTEST
static void desktop_session_test_watch(int bus,int handle,
	const ipcbus_message*message,void*opaque){
	(void)bus;
	(void)handle;
	(void)message;
	(void)opaque;
}

static int32_t desktop_session_on_test_app(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata){
	const char*path=ipcbus_view_string(ipcbus_view_get(message->value,"path"),NULL);
	ipcbus_result result={0};
	int events=-1,watch=-1,error=0;
	(void)call;
	(void)userdata;
	if(message->uid||!path||strncmp(path,"/system/apps/instances/i",24)||
		strchr(path+24,'/'))return -EACCES;
	if(ipcbus_read_property(bus,path,"Process",&result)<0)
		error=errno;
	else if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_MAP)
		error=EPROTO;
	if(!error)
		events=ipcbus_subscribe(bus,path,"Events",desktop_session_test_watch,NULL);
	if(!error&&events<0)
		error=errno;
	if(!error)
		watch=ipcbus_watch_properties(bus,"/system/apps/instances",
			desktop_session_test_watch,NULL);
	if(!error&&watch<0)
		error=errno;
	if(events>=0)ipcbus_close(events);
	if(watch>=0)ipcbus_close(watch);
	ipcbus_result_release(bus,&result);
	return error?-error:0;
}
#endif

static int desktop_session_wm_state(
	void*opaque,pid_t tgid,bool*background,bool*user_interaction
){
	(void)opaque;
	return desktop_activity_wm_state(
		&desktop_session_wm_cache,tgid,background,user_interaction
	);
}

/* The boot menu chose the desktop and stays up until a shell shows, so the screen never goes empty. */
static int32_t desktop_session_on_continue(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus,(void)userdata;
	if(!desktop_session_authorized(bus,message,call,"bootmenu"))return -EACCES;
	desktop_session_menu_continued=1;
	return 0;
}

/* A shell is on the screen: DesktopShown tells whatever waits for it, such as that boot menu. */
static int32_t desktop_session_on_shown(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	ipcbus_value*shown;
	int r;
	(void)bus,(void)userdata;
	if(!desktop_session_authorized(bus,message,call,"shell"))return -EACCES;
	if(!(shown=ipcbus_value_int(1)))return -errno;
	r=ipcbus_property_set(desktop_session_shown_property,shown);
	ipcbus_value_free(shown);
	return r<0?-errno:0;
}

static int desktop_session_catalog_load(void){
	gui_app_registry registry={0};
	int result=-1,saved=0;
	if(gui_app_registry_query(&registry)<0&&
		gui_app_registry_load_dir(&registry,GUI_APP_REGISTRY_DIRECTORY)<0){
		saved=errno;
		goto done;
	}
	for(size_t i=0;i<registry.count;i++){
		if(gui_activity_catalog_import_entry(&desktop_session_catalog,
			&registry.items[i])<0){
			saved=errno;
			gui_activity_catalog_clear(&desktop_session_catalog);
			gui_activity_catalog_init(&desktop_session_catalog);
			goto done;
		}
	}
	result=0;
done:
	gui_app_registry_clear(&registry);
	if(result<0)errno=saved;
	return result;
}

/* Publish the session API before services start; -1 and errno leaves it running without a bus. */
static int desktop_session_bus_open(desktop_session*session){
	ipcbus_value*initial;
	ipcbus_writer topology,windows;
	const char*published=getenv("ESYSMGR_BUS_FD");
	int bus,fd=-1,saved;
#ifdef CONFIG_SELFTEST
	int test_app=-1;
#endif
	if(published){
		char*end;
		long value=strtol(published,&end,10);
		if(*published<=' '||*end||value<3||value>INT_MAX){errno=EINVAL;return -1;}
		fd=(int)value;
		bus=ipcbus_import(fd);
		close(fd);
	}else bus=ipcbus_create();
	if(bus<0)return -1;
	desktop_session_identity_bus=bus;
	desktop_session_activity_bus.method=-1;
	if(desktop_activity_wm_cache_open(&desktop_session_wm_cache,bus)<0){
		saved=errno;
		desktop_session_identity_bus=-1;
		(void)ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	gui_activity_catalog_init(&desktop_session_catalog);
	if(desktop_session_catalog_load()<0)
		aux_log(AUX_LOG_WARN,"desktop-session","load activity catalog: %s",strerror(errno));
	if(!(desktop_session_activity=desktop_activity_session_create())){
		saved=errno;
		desktop_activity_wm_cache_close(&desktop_session_wm_cache);
		gui_activity_catalog_clear(&desktop_session_catalog);
		desktop_session_identity_bus=-1;
		(void)ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	if(!(initial=ipcbus_value_int(0))){
		saved=errno;
		desktop_activity_wm_cache_close(&desktop_session_wm_cache);
		desktop_activity_session_destroy(desktop_session_activity);
		desktop_session_activity=NULL;
		gui_activity_catalog_clear(&desktop_session_catalog);
		desktop_session_identity_bus=-1;
		(void)ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	ipcbus_writer_init(&topology,NULL,0);
	desktop_session_write_topology(&topology,&session->multimon);
	ipcbus_writer_init(&windows,NULL,0);
	desktop_session_write_windows(&windows,&session->multimon);
	if(ipcbus_set_mode(bus,0510)<0||desktop_activity_bus_open(
		&desktop_session_activity_bus,bus,GUI_SESSION_PATH,&desktop_session_catalog,
		desktop_session_activity,desktop_activity_pkgd_identity,desktop_session_wm_state,
		&desktop_session_identity_bus
	)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Logout",desktop_session_on_logout,NULL)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Continue",desktop_session_on_continue,NULL)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Shown",desktop_session_on_shown,NULL)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"RegisterWindow",
			desktop_session_on_register_window,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"UnregisterWindow",
			desktop_session_on_unregister_window,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"MoveWindowPrepare",
			desktop_session_on_move_window_prepare,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"MoveWindowCommit",
			desktop_session_on_move_window_commit,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"MoveWindowAbort",
			desktop_session_on_move_window_abort,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"MoveWindowStatus",
			desktop_session_on_move_window_status,session)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"SetWorkspace",
			desktop_session_on_workspace,session)<0||
		ipcbus_set_mode(bus,0444)<0||
		(desktop_session_shown_property=ipcbus_create_property(
			bus,GUI_SESSION_PATH,"DesktopShown",0,initial,NULL,NULL
		))<0||
		(desktop_session_topology_property=ipcbus_create_property_writer(
			bus,GUI_SESSION_PATH,"Topology",IPCBUS_PROP_READONLY,&topology,NULL,NULL
		))<0||
		(desktop_session_windows_property=ipcbus_create_property_writer(
			bus,GUI_SESSION_PATH,"Windows",IPCBUS_PROP_READONLY,&windows,NULL,NULL
		))<0||
		(desktop_session_state_channel=ipcbus_create_channel(
			bus,GUI_SESSION_PATH,"desktop-session"
		))<0||ipcbus_chmod(desktop_session_shown_property,0444)<0||
		desktop_saved_state_open(&desktop_session_saved_state,bus)<0){
		saved=errno;
		desktop_activity_bus_close(&desktop_session_activity_bus);
		desktop_activity_session_destroy(desktop_session_activity);
		desktop_session_activity=NULL;
		gui_activity_catalog_clear(&desktop_session_catalog);
		desktop_session_identity_bus=-1;
		desktop_saved_state_close(&desktop_session_saved_state);
		desktop_activity_wm_cache_close(&desktop_session_wm_cache);
		ipcbus_writer_fini(&topology);
		ipcbus_writer_fini(&windows);
		ipcbus_value_free(initial);
		(void)ipcbus_destroy(bus);
		desktop_session_shown_property=-1;
		desktop_session_topology_property=-1;
		desktop_session_windows_property=-1;
		desktop_session_state_channel=-1;
		errno=saved;
		return -1;
	}
#ifdef CONFIG_SELFTEST
	test_app=ipcbus_create_method(bus,GUI_SESSION_PATH,"TestAppRead",
		desktop_session_on_test_app,NULL);
	if(test_app<0||ipcbus_chmod(test_app,0777)<0){
		saved=errno;
		desktop_activity_bus_close(&desktop_session_activity_bus);
		desktop_activity_session_destroy(desktop_session_activity);
		desktop_session_activity=NULL;
		gui_activity_catalog_clear(&desktop_session_catalog);
		desktop_session_identity_bus=-1;
		desktop_saved_state_close(&desktop_session_saved_state);
		desktop_activity_wm_cache_close(&desktop_session_wm_cache);
		ipcbus_writer_fini(&topology);
		ipcbus_writer_fini(&windows);
		ipcbus_value_free(initial);
		(void)ipcbus_destroy(bus);
		desktop_session_shown_property=-1;
		desktop_session_topology_property=-1;
		desktop_session_windows_property=-1;
		desktop_session_state_channel=-1;
		errno=saved;
		return -1;
	}
#endif
	ipcbus_writer_fini(&topology);
	ipcbus_writer_fini(&windows);
	ipcbus_value_free(initial);
	return bus;
}

static void desktop_session_bus_close(int bus){
	if(bus<0)return;
	desktop_saved_state_close(&desktop_session_saved_state);
	desktop_activity_bus_close(&desktop_session_activity_bus);
	desktop_activity_wm_cache_close(&desktop_session_wm_cache);
	desktop_activity_session_destroy(desktop_session_activity);
	desktop_session_activity=NULL;
	gui_activity_catalog_clear(&desktop_session_catalog);
	desktop_session_identity_bus=-1;
	(void)ipcbus_destroy(bus);
}

static desktop_session*desktop_session_active;
static bool desktop_session_images_up;
static bool desktop_session_outputs_pending;

static void desktop_session_apply_smoke_options(
	desktop_session_options*options
)
{
#ifdef CONFIG_SELFTEST
	const char *marker;
#endif

	if (!options)
		return;
#ifdef CONFIG_SELFTEST
	marker = getenv("AUX_DESKTOP_SESSION_SHELL_INPUT_FILE");
	if (marker && marker[0] && access(marker, F_OK) == 0) {
		options->once = true;
		options->no_notifications = true;
		options->no_assistive = true;
		options->no_images = true;
		options->exercise_launcher = true;
		options->bootmenu = false;
		memcpy(options->mode, "mobile", sizeof("mobile"));
		return;
	}
	marker = getenv("AUX_DESKTOP_SESSION_SMOKE_FILE");
	if (!marker || !marker[0] || access(marker, F_OK) < 0)
		return;
	options->once = true;
	options->no_notifications = true;
	options->no_assistive = true;
	options->no_images = true;
	options->exercise_handheld = true;
	options->bootmenu = false;
	memcpy(options->mode, "handheld", sizeof("handheld"));
#endif
}

static int desktop_session_authorize(
	void*opaque,const char*path,pid_t child,const char*method
){
	ipcbus_result result={.timeout_ms=150};
	ipcbus_writer writer;
	int fd,r,saved;
	(void)opaque;
	if(desktop_session_main_bus<0){errno=ENOTCONN;return -1;}
	if((fd=pidfd_open(child,0))<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"tgid");
	ipcbus_write_int(&writer,child);
	ipcbus_write_key(&writer,"process");
	ipcbus_write_fd(&writer,fd);
	ipcbus_write_map_end(&writer);
	r=ipcbus_call_method_writer(desktop_session_main_bus,path,method,&writer,&result);
	saved=errno;
	if(!r){
		saved=-result.status;
		r=saved?-1:0;
		ipcbus_result_release(desktop_session_main_bus,&result);
	}
	ipcbus_writer_fini(&writer);
	close(fd);
	errno=saved;
	return r;
}

static int desktop_session_authorize_shell(void*opaque,const char*path,pid_t child){
	return desktop_session_authorize(opaque,path,child,"AuthorizeShell");
}

static int desktop_session_authorize_touchpad(void*opaque,const char*path,pid_t child){
	return desktop_session_authorize(opaque,path,child,"AuthorizeTouchpad");
}

/* The shell a root session runs is a child of it, and so in the unit's own group: no application is. */
static bool desktop_session_from_shell(int bus,const ipcbus_message*message,const char*display){
	if(!geteuid())return message&&!message->uid&&ipcbus_peer_in_unit(bus,message,"desktop-session");
	return ipcbus_peer_display_component(bus,message,"desktop-session",display,"shell");
}

static int32_t desktop_session_on_launch_app(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata){
	desktop_session_launch_context*context=userdata;
	ipcbus_writer request,response;
	ipcbus_result reply={0};
	const char*app;
	int proxy=-1,result;
	int64_t pid,handle;
	if(!context||!desktop_session_from_shell(bus,message,context->display))
		return ipcbus_reply_error(call,-EACCES,
			DESKTOP_SESSION_ERROR "AccessDenied",strerror(EACCES));
	app=ipcbus_view_string(ipcbus_view_get(message->value,"app"),NULL);
	if(!app||ipcbus_view_count(message->value)!=1||!gui_app_registry_id_valid(app))
		return ipcbus_reply_error(call,-EINVAL,
			DESKTOP_SESSION_ERROR "InvalidArguments",strerror(EINVAL));
	if((proxy=ipcbus_create())<0)return -errno;
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"role");ipcbus_write_string(&request,"app");
	ipcbus_write_key(&request,"display");ipcbus_write_string(&request,context->display);
	ipcbus_write_key(&request,"app");ipcbus_write_string(&request,app);
	ipcbus_write_map_end(&request);
	if(request.error)result=-request.error;
	else if(ipcbus_call_method_writer(proxy,"/system/esysmgr","SpawnDelegated",
		&request,&reply)<0)result=-errno;
	else result=reply.status<0?-reply.status:0;
	ipcbus_writer_fini(&request);
	if(result){
		ipcbus_result_release(proxy,&reply);ipcbus_destroy(proxy);
		return ipcbus_reply_error(call,-result,
			DESKTOP_SESSION_ERROR "LaunchFailed",strerror(result));
	}
	/* The handle is 0 when an app started elsewhere took the launch. */
	if(!ipcbus_view_int(ipcbus_view_get(reply.value,"pid"),&pid)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"handle"),&handle)||
		pid<=0||handle<0){
		ipcbus_result_release(proxy,&reply);ipcbus_destroy(proxy);
		return ipcbus_reply_error(call,-EPROTO,
			DESKTOP_SESSION_ERROR "LaunchFailed",strerror(EPROTO));
	}
	ipcbus_result_release(proxy,&reply);
	ipcbus_destroy(proxy);
	ipcbus_writer_init(&response,NULL,0);
	ipcbus_write_map_begin(&response);
	ipcbus_write_key(&response,"pid");ipcbus_write_int(&response,pid);
	ipcbus_write_key(&response,"handle");ipcbus_write_int(&response,handle);
	ipcbus_write_map_end(&response);
	if(response.error){
		result=response.error;ipcbus_writer_fini(&response);return -result;
	}
	result=ipcbus_reply_writer(call,0,&response)<0?-errno:0;
	ipcbus_writer_fini(&response);
	return result;
}

static pid_t desktop_session_posix_spawn_delegated(
	void*opaque,const char*role,const char*display,char*const args[],uint64_t*handle
){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int64_t pid_value,handle_value;
	const char*log=getenv("AUX_ACCESSIBILITY_LOG");
	int result,output=-1;
	(void)opaque;
	if(desktop_session_main_bus<0||!role||!display||!handle){errno=EINVAL;return -1;}
	/* The service manager starts it, so it is handed the log it would have been given here. */
	if(!strcmp(role,"assistive")&&log&&log[0]&&
		(output=open(log,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0){
		static bool warned;
		if(!warned)aux_log(AUX_LOG_WARN,"desktop-session","assistive log %s: %s",log,strerror(errno));
		warned=true;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"role");ipcbus_write_string(&writer,role);
	ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	if(args&&args[0]){
		ipcbus_write_key(&writer,"args");
		ipcbus_write_array_begin(&writer);
		for(size_t index=0;args[index];index++)ipcbus_write_string(&writer,args[index]);
		ipcbus_write_array_end(&writer);
	}
	if(output>=0){
		ipcbus_write_key(&writer,"output");
		ipcbus_write_fd(&writer,output);
	}
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_call_method_writer(desktop_session_main_bus,
		"/system/esysmgr","SpawnDelegated",&writer,&reply);
	int saved=errno;
	ipcbus_writer_fini(&writer);
	if(output>=0)close(output);
	errno=saved;
	if(result<0){return -1;}
	if(reply.status<0){errno=-reply.status;ipcbus_result_release(desktop_session_main_bus,&reply);return -1;}
	if(!ipcbus_view_int(ipcbus_view_get(reply.value,"pid"),&pid_value)||
		!ipcbus_view_int(ipcbus_view_get(reply.value,"handle"),&handle_value)||
		pid_value<=0||handle_value<=0||pid_value>INT_MAX){
		ipcbus_result_release(desktop_session_main_bus,&reply);
		errno=EPROTO;
		return -1;
	}
	*handle=(uint64_t)handle_value;
	ipcbus_result_release(desktop_session_main_bus,&reply);
	return (pid_t)pid_value;
}

static int desktop_session_posix_signal_delegated(
	void*opaque,uint64_t handle,int signal_number
){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	int result;
	(void)opaque;
	if(desktop_session_main_bus<0||!handle||signal_number<=0){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,(int64_t)handle);
	ipcbus_write_key(&writer,"signal");ipcbus_write_int(&writer,signal_number);
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;ipcbus_writer_fini(&writer);return -1;}
	result=ipcbus_call_method_writer(desktop_session_main_bus,
		"/system/esysmgr","SignalDelegated",&writer,&reply);
	ipcbus_writer_fini(&writer);
	if(result<0)return -1;
	if(reply.status<0){errno=-reply.status;result=-1;}
	else result=0;
	ipcbus_result_release(desktop_session_main_bus,&reply);
	return result;
}

static void desktop_session_delegated_watch(
	int bus,int watch,const ipcbus_message*message,void*userdata
){
	int64_t handle,status;
	(void)bus;(void)watch;(void)userdata;
	if(!message||!desktop_session_active)return;
	if(message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP){
		if(desktop_session_delegated_lost(desktop_session_active)<0)
			aux_log(AUX_LOG_ERR,"desktop-session","delegated events: %s",strerror(errno));
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"handle"),&handle)||
		!ipcbus_view_int(ipcbus_view_get(message->value,"status"),&status)||
		handle<=0)return;
	(void)desktop_session_delegated_exit(
		desktop_session_active,(uint64_t)handle,(int)status
	);
}

static void desktop_session_outputs_watch(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus,(void)watch,(void)userdata;
	aux_log(AUX_LOG_DEBUG,"desktop-session","output event type=%d",message->type);
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_EVENT||
		message->type==IPCBUS_MSG_LOST)desktop_session_outputs_pending=true;
}

/* imaged's methods came on the bus: the wait ends, and what waited for it starts. */
static void desktop_session_images_watch(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus,(void)watch,(void)userdata;
	if(message->type==IPCBUS_MSG_UP)desktop_session_images_up=true;
	else if(message->type==IPCBUS_MSG_HANGUP)desktop_session_images_up=false;
}

static bool desktop_session_posix_ready(void*opaque,enum desktop_session_service_id id){
	ipcbus_result listing={0};
	bool served;
	(void)opaque;
	if(id!=DESKTOP_SESSION_SERVICE_IMAGES||desktop_session_images_up)return true;
	/* Without a bus to ask, nothing waits. */
	if(desktop_session_main_bus<0)return true;
	if(ipcbus_list(desktop_session_main_bus,IMAGED_BUS_PATH,&listing)<0)return false;
	served=listing.status>=0&&ipcbus_view_count(listing.value)>0;
	ipcbus_result_release(desktop_session_main_bus,&listing);
	return served;
}

/* The manager at wm_path, the process pid, published that it holds its output. */
static bool desktop_session_posix_wm_ready(void*opaque,const char*wm_path,
	pid_t pid){
	(void)opaque;
	/* Without a bus to ask, nothing waits. */
	if(desktop_session_main_bus<0)return true;
	return desktop_session_wm_ready_on_bus(desktop_session_main_bus,wm_path,pid);
}

/* Until the next supervision step, answering the bus meanwhile. */
static int desktop_session_wait(int bus,unsigned milliseconds){
	struct pollfd ready={.fd=bus,.events=POLLIN};
	if(bus<0)return desktop_session_posix_sleep(NULL,milliseconds);
	if(poll(&ready,1,(int)milliseconds)<0)return errno==EINTR?0:-1;
	if(ready.revents&POLLIN&&ipcbus_poll(bus,0)<0&&errno!=EINTR)return -1;
	return 0;
}

static const desktop_session_process_ops desktop_session_posix_process={
	.spawn_delegated=desktop_session_posix_spawn_delegated,
	.spawn=desktop_session_posix_spawn,
	.wait=desktop_session_posix_wait,
	.signal_group=desktop_session_posix_signal_group,
	.signal_delegated=desktop_session_posix_signal_delegated,
	.ready=desktop_session_posix_ready,
	.wm_ready=desktop_session_posix_wm_ready,
	.authorize_shell=desktop_session_authorize_shell,
	.authorize_touchpad=desktop_session_authorize_touchpad,
};

static const desktop_session_clock_ops desktop_session_posix_clock={
	.now_ms=desktop_session_posix_now,
	.sleep_ms=desktop_session_posix_sleep,
};

int desktop_session_main(int argc,char**argv){
	static desktop_session_options options;
	static desktop_session session;
	desktop_session_process_ops process=desktop_session_posix_process;
	int parsed,result,bus;
	bool automatic;
	/* The components of a session that is root are its own children. */
	if(!geteuid())process.spawn_delegated=NULL;
	aux_boot_milestone("boot progress: desktop session entered");
	desktop_session_options_init(&options);
	parsed=desktop_session_options_parse(argc,argv,&options);
	if(parsed>0){
		desktop_session_options_usage(argv[0]);
		desktop_session_options_destroy(&options);
		return 0;
	}
	if(parsed<0){
		aux_log(AUX_LOG_ERR,"desktop-session","invalid options");
		desktop_session_options_usage(argv[0]);
		desktop_session_options_destroy(&options);
		return 2;
	}
	desktop_session_apply_smoke_options(&options);
	desktop_session_check_bootmenu(&options,DESKTOP_SESSION_BOOTMENU_APP);
	automatic=!options.display_count;
	options.supervisor_pid=getpid();
	if(signal(SIGTERM,desktop_session_signal_handler)==SIG_ERR||
		signal(SIGINT,desktop_session_signal_handler)==SIG_ERR||
		signal(SIGHUP,desktop_session_signal_handler)==SIG_ERR){
		aux_log(AUX_LOG_ERR,"desktop-session","signal: %s",strerror(errno));
		desktop_session_options_destroy(&options);
		return 1;
	}
	/* Before the programs start, so they find the session there. */
	bus=desktop_session_bus_open(&session);
	if(bus<0&&getenv("ESYSMGR_BUS_FD")){
		aux_log(AUX_LOG_ERR,"desktop-session","bus: %s",strerror(errno));
		desktop_session_options_destroy(&options);
		return 1;
	}
	if(bus<0)
		aux_log(AUX_LOG_WARN,"desktop-session","bus: %s",strerror(errno));
	else if(ipcbus_watch_method(bus,IMAGED_BUS_PATH,"Icon",desktop_session_images_watch,NULL)<0)
		aux_log(AUX_LOG_WARN,"desktop-session","watch imaged: %s",strerror(errno));
	desktop_session_main_bus=bus;
	/* Subscribe before the snapshot so publication during discovery is replayed. */
	if(automatic&&(bus<0||ipcbus_subscribe(bus,"/kernel/window","OutputsChanged",
		desktop_session_outputs_watch,NULL)<0)){
		aux_log(AUX_LOG_ERR,"desktop-session","watch outputs: %s",strerror(errno));
		desktop_session_bus_close(bus);
		desktop_session_options_destroy(&options);
		return 1;
	}
	aux_boot_milestone("boot progress: desktop discovering displays");
	if(desktop_session_discover_displays(&options,NULL,NULL)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","discover displays: %s",strerror(errno));
		desktop_session_bus_close(bus);
		desktop_session_options_destroy(&options);
		return 1;
	}
	if(bus>=0&&ipcbus_set_mode(bus,0510)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","LaunchApp mode: %s",strerror(errno));
		(void)ipcbus_destroy(bus);
		desktop_session_options_destroy(&options);
		return 1;
	}
	aux_boot_milestone("boot progress: desktop discovered displays");
	if(desktop_session_init(
		&session,&options,&process,
		&desktop_session_posix_clock,NULL
	)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","start: %s",strerror(errno));
		desktop_session_bus_close(bus);
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	if(desktop_session_sync_multimon(&session)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","topology: %s",strerror(errno));
		if(bus>=0)(void)ipcbus_destroy(bus);
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	desktop_session_active=&session;
	if(bus>=0&&ipcbus_subscribe(bus,"/system/esysmgr","DelegatedChanged",
		desktop_session_delegated_watch,NULL)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","delegated events: %s",strerror(errno));
		(void)desktop_session_shutdown(&session);
		(void)ipcbus_destroy(bus);desktop_session_main_bus=-1;
		desktop_session_active=NULL;
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	(void)desktop_session_publish_multimon(&session);
	if(bus>=0&&desktop_session_publish_launch_methods(
		bus,options.displays,options.display_count,desktop_session_on_launch_app
	)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","LaunchApp: %s",strerror(errno));
		(void)desktop_session_shutdown(&session);
		desktop_session_launch_contexts_close();
		(void)ipcbus_destroy(bus);
		desktop_session_active=NULL;
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	aux_boot_milestone("boot progress: desktop starting supervised programs");
	if(desktop_session_start(&session)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","start: %s",strerror(errno));
		(void)desktop_session_shutdown(&session);
		desktop_session_bus_close(bus);
		desktop_session_active=NULL;
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	aux_boot_milestone("boot progress: desktop supervisor running");
	while(desktop_session_running(&session)){
		if(desktop_session_received_signal){
			desktop_session_request_stop(&session,desktop_session_received_signal);
			desktop_session_received_signal=0;
		}
		if(desktop_session_menu_continued){
			desktop_session_continue_menu(&session);
			desktop_session_menu_continued=0;
		}
		if(!session.stopping&&desktop_session_outputs_pending){
			aux_log(AUX_LOG_DEBUG,"desktop-session","refreshing outputs before=%zu",
				options.display_count);
			desktop_session_outputs_pending=false;
			if(desktop_session_refresh_displays(&options,NULL,NULL)<0||
				desktop_session_sync_multimon(&session)<0||
				desktop_session_update_displays(&session)<0){
				aux_log(AUX_LOG_ERR,"desktop-session","update outputs: %s",strerror(errno));
				desktop_session_request_stop(&session,SIGTERM);
				break;
			}
			aux_log(AUX_LOG_DEBUG,"desktop-session","refreshed outputs after=%zu",
				options.display_count);
			if(bus>=0&&desktop_session_publish_launch_methods(
				bus,options.displays,options.display_count,desktop_session_on_launch_app
			)<0)aux_log(AUX_LOG_WARN,"desktop-session","LaunchApp: %s",strerror(errno));
		}
		if(desktop_session_step(&session)<0){
			aux_log(AUX_LOG_ERR,"desktop-session","supervise: %s",strerror(errno));
			desktop_session_request_stop(&session,SIGTERM);
			break;
		}
		if(session.stopping)break;
		if(desktop_session_running(&session)&&desktop_session_wait(bus,DESKTOP_SESSION_POLL_MS)<0){
			aux_log(AUX_LOG_ERR,"desktop-session","wait: %s",strerror(errno));
			desktop_session_request_stop(&session,SIGTERM);
			break;
		}
	}
	result=desktop_session_shutdown(&session);
	desktop_session_launch_contexts_close();
	desktop_session_bus_close(bus);
	desktop_session_active=NULL;
	desktop_session_destroy(&session);
	desktop_session_options_destroy(&options);
	return result<0?1:result;
}
