/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include"saved-state.h"
#include<gui/app-registry.h>
#include"../desktopd/activity-internal.h"
#include<aux-log.h>
#include<gui/image-protocol.h>
#include<gui/session.h>
#include<gui/wm-protocol.h>
#include<errno.h>
#include<fcntl.h>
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
		if(setpgid(0,0)<0)_exit(127);
		if(desktop_session_service_is_accessibility(service_id)){
			if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0)
				_exit(127);
			if(accessibility_log&&accessibility_log[0]){
				int output=open(accessibility_log,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
				if(output<0||dup2(output,STDOUT_FILENO)<0||dup2(output,STDERR_FILENO)<0)
					_exit(127);
				close(output);
			}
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

static bool desktop_session_authorized(const ipcbus_message*message,ipcbus_call*call){
	if(message->uid!=geteuid()){
		(void)ipcbus_reply_error(call,-EACCES,DESKTOP_SESSION_ERROR "AccessDenied",strerror(EACCES));
		return false;
	}
	return true;
}

/* Only the session's user may change its lifecycle. */
static int32_t desktop_session_on_logout(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus,(void)userdata;
	if(!desktop_session_authorized(message,call))return -EACCES;
	desktop_session_received_signal=SIGTERM;
	return 0;
}

static volatile sig_atomic_t desktop_session_menu_continued;
static int desktop_session_shown_property=-1;
static gui_activity_catalog desktop_session_catalog;
static gui_activity_session*desktop_session_activity;
static struct desktop_activity_bus desktop_session_activity_bus;
static int desktop_session_identity_bus=-1;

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
	if(!desktop_session_authorized(message,call))return -EACCES;
	desktop_session_menu_continued=1;
	return 0;
}

/* A shell is on the screen: DesktopShown tells whatever waits for it, such as that boot menu. */
static int32_t desktop_session_on_shown(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	ipcbus_value*shown;
	int r;
	(void)bus,(void)userdata;
	if(!desktop_session_authorized(message,call))return -EACCES;
	if(!(shown=ipcbus_value_int(1)))return -errno;
	r=ipcbus_property_set(desktop_session_shown_property,shown);
	ipcbus_value_free(shown);
	return r<0?-errno:0;
}

/*
 * The session on the bus: Logout, Continue, Shown and
 * DesktopShown between the boot menu and the shells. -1 and errno without
 * it, which leaves the session running as before.
 */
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

static int desktop_session_bus_open(void){
	ipcbus_value*initial;
	int bus,saved;
	if((bus=ipcbus_create())<0)return -1;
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
	if(ipcbus_set_mode(bus,0500)<0||desktop_activity_bus_open(
		&desktop_session_activity_bus,bus,GUI_SESSION_PATH,&desktop_session_catalog,
		desktop_session_activity,desktop_activity_pkgd_identity,desktop_session_wm_state,
		&desktop_session_identity_bus
	)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Logout",desktop_session_on_logout,NULL)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Continue",desktop_session_on_continue,NULL)<0||
		ipcbus_create_method(bus,GUI_SESSION_PATH,"Shown",desktop_session_on_shown,NULL)<0||
	#ifdef CONFIG_SELFTEST
		ipcbus_create_method(bus,GUI_SESSION_PATH,"TestAppRead",
			desktop_session_on_test_app,NULL)<0||
	#endif
		ipcbus_set_mode(bus,0444)<0||
		(desktop_session_shown_property=ipcbus_create_property(
			bus,GUI_SESSION_PATH,"DesktopShown",0,initial,NULL,NULL
		))<0||desktop_saved_state_open(&desktop_session_saved_state,bus)<0){
		saved=errno;
		desktop_activity_bus_close(&desktop_session_activity_bus);
		desktop_activity_session_destroy(desktop_session_activity);
		desktop_session_activity=NULL;
		gui_activity_catalog_clear(&desktop_session_catalog);
		desktop_session_identity_bus=-1;
		desktop_saved_state_close(&desktop_session_saved_state);
		desktop_activity_wm_cache_close(&desktop_session_wm_cache);
		ipcbus_value_free(initial);
		(void)ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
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

static int desktop_session_main_bus=-1;
static bool desktop_session_images_up;
static bool desktop_session_outputs_pending;

static void desktop_session_apply_smoke_options(
	desktop_session_options*options
)
{
	const char *marker;

	if (!options)
		return;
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

/*
 * The manager at wm_path, the process pid, published that it holds its
 * output: an object some other process made there, or an earlier manager
 * left, says nothing of this one.
 */
static bool desktop_session_posix_wm_ready(void*opaque,const char*wm_path,
	pid_t pid){
	char path[DESKTOP_SESSION_WM_PATH_MAX+16U];
	ipcbus_result listing={0};
	bool held=false;
	(void)opaque;
	/* Without a bus to ask, nothing waits. */
	if(desktop_session_main_bus<0)return true;
	if(snprintf(path,sizeof(path),"%s/" WM_READY_NAME,wm_path)>=(int)sizeof(path))return true;
	if(ipcbus_list(desktop_session_main_bus,path,&listing)<0)return false;
	if(listing.status>=0)
		for(size_t index=0;index<ipcbus_view_count(listing.value)&&!held;index++){
			int64_t maker;
			held=ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(listing.value,index),
				"pid"),&maker)&&maker==(int64_t)pid;
		}
	ipcbus_result_release(desktop_session_main_bus,&listing);
	return held;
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
	.spawn=desktop_session_posix_spawn,
	.wait=desktop_session_posix_wait,
	.signal_group=desktop_session_posix_signal_group,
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
	int parsed,result,bus;
	bool automatic;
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
	if((bus=desktop_session_bus_open())<0)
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
	if(desktop_session_discover_displays(&options,NULL,NULL)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","discover displays: %s",strerror(errno));
		desktop_session_bus_close(bus);
		desktop_session_options_destroy(&options);
		return 1;
	}
	if(desktop_session_init(
		&session,&options,&desktop_session_posix_process,
		&desktop_session_posix_clock,NULL
	)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","start: %s",strerror(errno));
		desktop_session_bus_close(bus);
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
	if(desktop_session_start(&session)<0){
		aux_log(AUX_LOG_ERR,"desktop-session","start: %s",strerror(errno));
		(void)desktop_session_shutdown(&session);
		desktop_session_bus_close(bus);
		desktop_session_destroy(&session);
		desktop_session_options_destroy(&options);
		return 1;
	}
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
				desktop_session_update_displays(&session)<0){
				aux_log(AUX_LOG_ERR,"desktop-session","update outputs: %s",strerror(errno));
				desktop_session_request_stop(&session,SIGTERM);
				break;
			}
			aux_log(AUX_LOG_DEBUG,"desktop-session","refreshed outputs after=%zu",
				options.display_count);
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
	desktop_session_bus_close(bus);
	desktop_session_destroy(&session);
	desktop_session_options_destroy(&options);
	return result<0?1:result;
}
