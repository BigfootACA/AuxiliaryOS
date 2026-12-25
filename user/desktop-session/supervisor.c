/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<aux-log.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<aux-log.h>
#define DESKTOP_SESSION_WEAK __attribute__((weak))
extern void gui_window_client_init(gui_window_client*) DESKTOP_SESSION_WEAK;
extern int gui_window_client_open(gui_window_client*,unsigned) DESKTOP_SESSION_WEAK;
extern int gui_window_client_close(gui_window_client*) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_cancel_touches(gui_window_client*,uint32_t,uint64_t) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_move(gui_window_client*,uint32_t,int64_t,int64_t,uint64_t) DESKTOP_SESSION_WEAK;
extern int gui_window_client_create(gui_window_client*,const gui_window_create_options*,uint32_t*) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_window(gui_window_client*,uint32_t,uint32_t,uint32_t,uint64_t,gui_window_manager_window*) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_set_visible(gui_window_client*,uint32_t,bool,uint64_t) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_close_window(gui_window_client*,uint32_t) DESKTOP_SESSION_WEAK;
extern int gui_window_client_manager_focus(gui_window_client*,uint32_t,bool,uint64_t) DESKTOP_SESSION_WEAK;
extern int gui_window_output_validate(unsigned,uint32_t,pid_t*,char*,size_t) DESKTOP_SESSION_WEAK;
#include<errno.h>
#include<ipcbus.h>
#include<signal.h>
#include<limits.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>

/* The standalone supervisor selftest does not link the IPCBUS main object. */
__attribute__((weak)) int desktop_session_publish_multimon(desktop_session*session){
	(void)session;
	return 0;
}
__attribute__((weak)) size_t desktop_session_release_disconnected_windows(desktop_session*session){
	(void)session;
	return 0;
}
__attribute__((weak)) void desktop_session_owner_watches_destroy(desktop_session*session){
	(void)session;
}

static desktop_session_service*session_service_for_pid(
	desktop_session*session,pid_t pid
){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running&&session->services[index].pid==pid)
			return &session->services[index];
	return NULL;
}

static const desktop_session_display*session_display_by_id(
	const desktop_session*session,uint32_t id
){
	for(size_t index=0;index<session->options->display_count;index++)
		if(session->options->displays[index].id==id)return &session->options->displays[index];
	return NULL;
}

static unsigned session_display_transport(const desktop_session_display*display){
	return desktop_session_display_transport(display);
}

static int session_migration_path(
	const desktop_session*session,uint32_t display,char*path,size_t length
){
	const desktop_session_display*entry=session_display_by_id(session,display);
	if(!entry||!path||!length){errno=ENODEV;return -1;}
	return gui_wm_client_path(entry->transport_index,path,length);
}

static int session_migration_window_birth(
	const char*path,uint32_t handle,uint64_t*birth
){
	struct wm_window_info*windows;
	size_t count=0;
	int result=-1;
	if(!path||!handle||!birth){errno=EINVAL;return -1;}
	if(!(windows=calloc(WM_SCENE_TASK_MAX,sizeof(*windows))))return -1;
	if(gui_wm_client_scene_tasks(path,windows,WM_SCENE_TASK_MAX,&count)<0)goto out;
	for(size_t index=0;index<count&&index<WM_SCENE_TASK_MAX;index++)
		if(windows[index].id==handle&&windows[index].birth){
			*birth=windows[index].birth;
			result=0;
			break;
		}
	if(result<0)errno=ENOENT;
out:
	free(windows);
	return result;
}

static int session_migration_freeze(void*opaque,const desktop_multimon_window*window){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	if(!window||window->display==DESKTOP_MULTIMON_DISPLAY_NONE)return 0;
	if(session_migration_path(session,window->display,path,sizeof(path))<0)return -1;
	return gui_wm_client_freeze_input(path,window->handle);
}

static int session_migration_cancel(void*opaque,const desktop_multimon_window*window){
	return session_migration_freeze(opaque,window);
}

static int session_migration_move(void*opaque,const desktop_multimon_window*window,
	uint32_t display,uint32_t workspace,const desktop_multimon_rect*rect){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	if(!window||!rect)return EINVAL;
	if(session_migration_path(session,display,path,sizeof(path))<0)return errno;
	if(gui_wm_client_move(path,window->handle,rect->x,rect->y,
		rect->width,rect->height,workspace)<0)return errno;
	return 0;
}

static int session_migration_create(void*opaque,const desktop_multimon_window*window,
	uint32_t display,uint32_t workspace,const desktop_multimon_rect*rect,
	uint32_t*replacement){
	desktop_session*session=opaque;
	char target_path[DESKTOP_SESSION_WM_PATH_MAX];
	char source_path[DESKTOP_SESSION_WM_PATH_MAX];
	const desktop_session_display*source;
	if(!session||!window||!rect||!replacement)return EINVAL;
	source=session_display_by_id(session,window->display);
	if(!source||gui_wm_client_path(source->transport_index,source_path,sizeof(source_path))<0||
		session_migration_path(session,display,target_path,sizeof(target_path))<0)return errno;
	if(gui_wm_client_migrate(target_path,source_path,window->handle,rect->x,rect->y,
		rect->width,rect->height,workspace,replacement)<0)return errno;
	return 0;
}

static int session_migration_retire(void*opaque,const desktop_multimon_window*window){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	uint64_t birth;
	if(!window||window->display==DESKTOP_MULTIMON_DISPLAY_NONE)return 0;
	if(session_migration_path(session,window->display,path,sizeof(path))<0)return errno;
	if(session_migration_window_birth(path,window->handle,&birth)<0)
		return errno==ENOENT?0:errno;
	if(gui_wm_client_close(path,window->handle,birth)<0&&errno!=ENOENT)return errno;
	return 0;
}

static int session_migration_focus(void*opaque,uint32_t seat,uint32_t window){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	(void)seat;
	for(size_t index=0;index<session->multimon.window_count;index++)
		if(session->multimon.windows[index].id==window){
			if(session_migration_path(session,session->multimon.windows[index].display,path,sizeof(path))<0)return -1;
			return gui_wm_client_focus(path,window);
		}
	errno=ENOENT;
	return -1;
}

static int session_migration_route(void*opaque,uint32_t seat,uint32_t window,uint64_t generation){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	(void)seat;
	for(size_t index=0;index<session->multimon.window_count;index++)
		if(session->multimon.windows[index].id==window){
			if(session_migration_path(session,session->multimon.windows[index].display,path,sizeof(path))<0)return -1;
			return gui_wm_client_route_input(path,window,generation);
		}
	errno=ENOENT;
	return -1;
}

static int session_migration_placeholder(void*opaque,const desktop_multimon_window*window,bool visible){
	desktop_session*session=opaque;
	char path[DESKTOP_SESSION_WM_PATH_MAX];
	if(!window||window->display==DESKTOP_MULTIMON_DISPLAY_NONE)return 0;
	if(session_migration_path(session,window->display,path,sizeof(path))<0)return -1;
	return gui_wm_client_placeholder(path,window->handle,visible);
}

static const desktop_multimon_migration_ops session_migration_ops={
	.freeze_input=session_migration_freeze,.cancel_input=session_migration_cancel,
	.move_window=session_migration_move,.create_destination=session_migration_create,
	.retire_window=session_migration_retire,.restore_focus=session_migration_focus,
	.route_input=session_migration_route,.show_placeholder=session_migration_placeholder,
};

int desktop_session_validate_window_lease(
	desktop_session*session,uint32_t display,uint32_t handle,pid_t owner_tgid,
	char*lease_name,size_t lease_capacity
){
	pid_t kernel_owner;
	const desktop_session_display*entry;
	if(!session||!handle||!lease_name||lease_capacity<2U){errno=EINVAL;return -1;}
	if(!session->window_validation_backend){errno=ENOTSUP;return -1;}
	entry=session_display_by_id(session,display);
	if(!entry||!entry->present||!gui_window_output_validate){errno=ENOTSUP;return -1;}
	if(gui_window_output_validate(entry->transport_index,handle,&kernel_owner,
		lease_name,lease_capacity)<0)return -1;
	if(owner_tgid<=0||kernel_owner!=owner_tgid){errno=EPERM;return -1;}
	return 0;
}

int desktop_session_validate_window(
	desktop_session*session,uint32_t display,uint32_t handle,pid_t owner_tgid
){
	char lease_name[32];
	return desktop_session_validate_window_lease(
		session,display,handle,owner_tgid,lease_name,sizeof(lease_name)
	);
}

static int session_status_code(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int session_now(desktop_session*session,uint64_t*value){
	if(!session->clock||!session->clock->now_ms){errno=ENOSYS;return -1;}
	return session->clock->now_ms(session->backend_opaque,value);
}

static size_t session_add_arg(
	char**arguments,size_t capacity,size_t count,const char*argument
){
	if(count>=capacity-1U)return SIZE_MAX;
	arguments[count]=(char*)argument;
	return count+1;
}

static unsigned session_unbound_input_display(
	const desktop_session_options*options
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].transport_index==0)return 0;
	return options->displays[0].transport_index;
}

static const char*session_delegated_role(const desktop_session_service*service){
	switch(service->id){
		case DESKTOP_SESSION_SERVICE_WINDOW_MANAGER:return "wm";
		case DESKTOP_SESSION_SERVICE_NOTIFICATIONS:return "notification";
		case DESKTOP_SESSION_SERVICE_ASSISTIVE:return "assistive";
		case DESKTOP_SESSION_SERVICE_SHELL:return "shell";
		case DESKTOP_SESSION_SERVICE_IMAGES:return "imaged";
		case DESKTOP_SESSION_SERVICE_BOOTMENU:return "bootmenu";
		default:return NULL;
	}
}

static int session_signal(
	desktop_session*session,desktop_session_service*service,int signal_number
){
	if(service->delegated&&service->handle&&session->process->signal_delegated)
		return session->process->signal_delegated(
			session->backend_opaque,service->handle,signal_number
		);
	return session->process->signal_group(
		session->backend_opaque,service->pid,signal_number
	);
}

static size_t session_build_argv(
	const desktop_session*session,desktop_session_service*service,
	char**arguments,size_t capacity
){
	const desktop_session_options*options=session->options;
	const char*display=options->displays[service->display_index].text;
	const char*output_mode=options->displays[service->display_index].mode;
	const char*mode=output_mode?:options->mode;
	unsigned transport_index=desktop_session_display_transport(
		&options->displays[service->display_index]);
	unsigned input_display_id=session_unbound_input_display(options);
	size_t count=0;
	service->touchpad_wm_path[0]='\0';
	if(service->id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER){
		count=session_add_arg(arguments,capacity,count,"/bin/window-manager");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--path");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,service->wm_path);
		if(count==SIZE_MAX)return SIZE_MAX;
		/* Every output of a kiosk is covered by its manager from the start, shell or no shell. */
		if(options->kiosk[0]){
			count=session_add_arg(arguments,capacity,count,"--kiosk-armed");
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(output_mode||options->mode_explicit){
			count=session_add_arg(arguments,capacity,count,"--mode");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,mode);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->watch_shape_explicit){
			count=session_add_arg(arguments,capacity,count,"--watch-shape");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->watch_shape);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->watch_input_explicit){
			count=session_add_arg(arguments,capacity,count,"--watch-input");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->watch_input);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		count=session_add_arg(arguments,capacity,count,"--nav");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,options->nav);
		if(count==SIZE_MAX)return SIZE_MAX;
		/* Without --dpi each program follows the density its display reports. */
		if(options->dpi[0]){
			count=session_add_arg(arguments,capacity,count,"--dpi");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->dpi);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->cutout[0]){
			count=session_add_arg(arguments,capacity,count,"--cutout");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->cutout);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->hinge[0]&&options->hinge_display==transport_index){
			count=session_add_arg(arguments,capacity,count,"--hinge");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->hinge);
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,"--hinge-gap");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->hinge_gap);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		/* A delegated manager is not our child, so it is told whom to watch. */
		if(session->process->spawn_delegated&&options->supervisor_pid>0){
			count=session_add_arg(arguments,capacity,count,"--session-pid");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,session->supervisor_pid);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}else if(service->id==DESKTOP_SESSION_SERVICE_IMAGES){
		count=session_add_arg(arguments,capacity,count,"/bin/imaged");
		if(count==SIZE_MAX)return SIZE_MAX;
	}else if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU){
		count=session_add_arg(arguments,capacity,count,"/bin/bootmenu");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--startup");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->bootmenu_default[0]){
			count=session_add_arg(arguments,capacity,count,"--default");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->bootmenu_default);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->bootmenu_timeout[0]){
			count=session_add_arg(arguments,capacity,count,"--timeout");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->bootmenu_timeout);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}else if(service->id==DESKTOP_SESSION_SERVICE_NOTIFICATIONS){
		count=session_add_arg(arguments,capacity,count,"/bin/notificationd");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
	}else if(service->id==DESKTOP_SESSION_SERVICE_ASSISTIVE){
		count=session_add_arg(arguments,capacity,count,"/bin/assistive");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--print");
		if(count==SIZE_MAX)return SIZE_MAX;
	}else{
		count=session_add_arg(arguments,capacity,count,"/bin/desktop-shell");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--wm");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,service->wm_path);
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->kiosk[0]&&service->display_index==0){
			count=session_add_arg(arguments,capacity,count,"--kiosk");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->kiosk);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->supervisor_pid>0){
			count=session_add_arg(arguments,capacity,count,"--session-pid");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,session->supervisor_pid);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		for(size_t index=0;index<options->input_count;index++){
			const desktop_session_input*input=&options->inputs[index];
			if(input->display_bound&&input->display_id!=transport_index)continue;
			if(!input->display_bound&&transport_index!=input_display_id)continue;
			count=session_add_arg(
				arguments,capacity,count,
				input->display_bound?"--input-display":"--input"
			);
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,input->path);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->touchpad_output_set&&transport_index==0){
			int length=snprintf(
				service->touchpad_wm_path,sizeof(service->touchpad_wm_path),
				WM_BUS_PREFIX "%u",
				options->touchpad_output
			);
			if(length<0||(size_t)length>=sizeof(service->touchpad_wm_path))return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,"--touchpad-wm");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,service->touchpad_wm_path);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		/* What nobody asked for on the command line is left to the shell's settings. */
		if(output_mode||options->mode_explicit||strcmp(mode,"auto")){
			count=session_add_arg(arguments,capacity,count,"--mode");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,mode);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->watch_shape_explicit){
			count=session_add_arg(arguments,capacity,count,"--watch-shape");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->watch_shape);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->watch_input_explicit){
			count=session_add_arg(arguments,capacity,count,"--watch-input");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->watch_input);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		count=session_add_arg(arguments,capacity,count,"--theme");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,options->theme);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,"--nav");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,capacity,count,options->nav);
		if(count==SIZE_MAX)return SIZE_MAX;
		/* Without --dpi each program follows the density its display reports. */
		if(options->dpi[0]){
			count=session_add_arg(arguments,capacity,count,"--dpi");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->dpi);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->cutout[0]){
			count=session_add_arg(arguments,capacity,count,"--cutout");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,capacity,count,options->cutout);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->exercise_handheld){
			count=session_add_arg(arguments,capacity,count,"--exercise-handheld");
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->once){
			count=session_add_arg(arguments,capacity,count,"--once");
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->exercise_launcher){
			count=session_add_arg(arguments,capacity,count,"--exercise-launcher");
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}
	arguments[count]=NULL;
	return count;
}

/* The service manager names the program and adds the display and --startup itself. */
static void session_delegated_arguments(char**arguments){
	size_t kept=0;
	for(size_t i=1;arguments[i];i++){
		if(!strcmp(arguments[i],"--startup"))continue;
		if(!strcmp(arguments[i],"--display")){
			if(arguments[i+1])i++;
			continue;
		}
		arguments[kept++]=arguments[i];
	}
	arguments[kept]=NULL;
}

static const char*session_delegated_role(const desktop_session_service*service);

static unsigned session_log_output(
	const desktop_session*session,const desktop_session_service*service
){
	return desktop_session_display_transport(&session->options->displays[service->display_index]);
}

static int session_schedule_restart(
	desktop_session*session,desktop_session_service*service,uint64_t now
){
	uint64_t delay;
	if(!service->restart_count||
		now<service->restart_window_start||
		now-service->restart_window_start>=DESKTOP_SESSION_RESTART_WINDOW_MS){
		service->restart_window_start=now;
		service->restart_count=0;
	}
	aux_log(AUX_LOG_WARN,"desktop-session","%s on output %u ended with status %#x",
		session_delegated_role(service),session_log_output(session,service),
		(unsigned)service->last_status);
	if(service->restart_count>=DESKTOP_SESSION_RESTART_LIMIT){
		aux_log(AUX_LOG_ERR,"desktop-session","%s keeps failing; stopping the session",
			session_delegated_role(service));
		service->failed=true;
		service->enabled=false;
		session->result=session->result?:1;
		desktop_session_request_stop(session,SIGTERM);
		return -1;
	}
	service->restart_count++;
	delay=(uint64_t)DESKTOP_SESSION_RESTART_BASE_MS<<(
		service->restart_count-1
	);
	if(delay>DESKTOP_SESSION_RESTART_MAX_DELAY_MS)
		delay=DESKTOP_SESSION_RESTART_MAX_DELAY_MS;
	service->next_restart=now>UINT64_MAX-delay?UINT64_MAX:now+delay;
	return 0;
}

static bool session_has_pending_shell(const desktop_session*session);

int desktop_session_delegated_exit(
	desktop_session*session,uint64_t handle,int status
){
	desktop_session_service*service=NULL;
	if(!session||!handle){errno=EINVAL;return -1;}
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running&&session->services[index].delegated&&
			session->services[index].handle==handle){
			service=&session->services[index];break;
		}
	if(!service){errno=ENOENT;return -1;}
	service->running=false;
	service->pid=0;
	service->handle=0;
	service->delegated=false;
	service->last_status=status;
	if(service->retired)return 0;
	if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU){
		service->enabled=false;
		return 0;
	}
	if(service->id==DESKTOP_SESSION_SERVICE_SHELL&&session->options->once){
		int code=session_status_code(status);
		service->enabled=false;
		if(code&&!session->result)session->result=code;
		if(!session_has_pending_shell(session))desktop_session_request_stop(session,SIGTERM);
		return 0;
	}
	if(!session->stopping){
		uint64_t now;
		if(session_now(session,&now)<0)return -1;
		return session_schedule_restart(session,service,now);
	}
	return 0;
}

int desktop_session_delegated_lost(desktop_session*session){
	bool found=false;
	if(!session){errno=EINVAL;return -1;}
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->running||!service->delegated)continue;
		found=true;
		service->running=false;
		service->pid=0;
		service->handle=0;
		service->delegated=false;
		service->enabled=false;
		service->failed=true;
		service->last_status=ECONNRESET;
	}
	if(found){
		session->result=session->result?:1;
		desktop_session_request_stop(session,SIGTERM);
	}
	return 0;
}

static int session_spawn(
	desktop_session*session,desktop_session_service*service
){
	char**arguments;
	size_t capacity,count;
	pid_t pid;
	uint64_t handle=0;
	const char*role=session_delegated_role(service);
	char delegated_display[24];
	int saved;
	if(session->options->input_count>(SIZE_MAX-30U)/2U){errno=EOVERFLOW;return -1;}
	capacity=30U+2U*session->options->input_count;
	if(!(arguments=calloc(capacity,sizeof(*arguments))))return -1;
	count=session_build_argv(session,service,arguments,capacity);
	if(count==SIZE_MAX){free(arguments);errno=E2BIG;return -1;}
	if(role&&session->process->spawn_delegated){
		if(snprintf(delegated_display,sizeof(delegated_display),"%u",
			desktop_session_display_transport(
				&session->options->displays[service->display_index]))>=
			(int)sizeof(delegated_display)){
			free(arguments);errno=ENAMETOOLONG;return -1;
		}
		session_delegated_arguments(arguments);
		pid=session->process->spawn_delegated(
			session->backend_opaque,role,
			delegated_display,arguments,&handle
		);
		service->delegated=pid>0;
	}else{
		service->delegated=false;
		pid=session->process->spawn(
			session->backend_opaque,service->path,arguments,service->id
		);
	}
	saved=errno;
	free(arguments);
	errno=saved;
	if(pid<=0){
		if(!errno)errno=EAGAIN;
		return -1;
	}
	service->pid=pid,service->running=true,service->next_restart=0;
	/* A manager that is started again must say again that it holds its output. */
	if(service->id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER)service->ready=false;
	service->shell_grant=(desktop_session_grant){0};
	service->touchpad_grant=(desktop_session_grant){0};
	service->handle=handle;
	if(session_now(session,&service->spawned_at)<0)service->spawned_at=0;
	return 0;
}

static bool session_has_children(const desktop_session*session){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running)return true;
	return false;
}

/*
 * imaged decodes every icon the desktop draws: until it serves, what draws
 * waits, or the first icons are decoded where they are drawn. It waits no
 * longer than DESKTOP_SESSION_IMAGES_WAIT_MS, nor for an imaged that failed.
 */
static bool session_images_pending(desktop_session*session,uint64_t now){
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*images=&session->services[index];
		if(images->id!=DESKTOP_SESSION_SERVICE_IMAGES)continue;
		if(!images->enabled||images->failed||images->ready||!session->process->ready)return false;
		if(images->running&&session->process->ready(session->backend_opaque,images->id)){
			images->ready=true;
			return false;
		}
		if(!images->running)return images->restart_count==0;
		return now-images->spawned_at<DESKTOP_SESSION_IMAGES_WAIT_MS;
	}
	return false;
}

bool desktop_session_wm_ready_on_bus(int bus,const char*wm_path,pid_t pid){
	char path[DESKTOP_SESSION_WM_PATH_MAX+16U];
	ipcbus_result listing={0};
	bool held=false;
	if(snprintf(path,sizeof(path),"%s/" WM_READY_NAME,wm_path)>=(int)sizeof(path))return true;
	if(ipcbus_list(bus,path,&listing)<0)return false;
	if(listing.status>=0)
		for(size_t index=0;index<ipcbus_view_count(listing.value)&&!held;index++){
			int64_t maker;
			held=ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(listing.value,index),
				"pid"),&maker)&&maker==(int64_t)pid;
		}
	ipcbus_result_release(bus,&listing);
	return held;
}

/*
 * What shows a window while its display's manager is still taking the output
 * races the claim, and the compositor answers either of them EBUSY. Such
 * services wait for the manager to hold the output, no longer than
 * DESKTOP_SESSION_WM_WAIT_MS of a manager's run, nor for a manager that
 * failed. One that is not running but will be, for it has yet to start or is
 * waiting to start again, is still to take the output: its last word on the
 * matter went with it.
 */
static bool session_manager_pending(
	desktop_session*session,const desktop_session_service*service,uint64_t now
){
	if(!session->process->wm_ready||
		service->id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER||
		service->id==DESKTOP_SESSION_SERVICE_IMAGES||
		service->id==DESKTOP_SESSION_SERVICE_ASSISTIVE)return false;
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*manager=&session->services[index];
		if(manager->id!=DESKTOP_SESSION_SERVICE_WINDOW_MANAGER||
			manager->display_index!=service->display_index)continue;
		if(!manager->enabled||manager->failed||manager->retired)return false;
		if(!manager->running)return true;
		if(manager->ready)return false;
		if(session->process->wm_ready(
			session->backend_opaque,manager->wm_path,manager->pid
		)){
			manager->ready=true;
			return false;
		}
		return now-manager->spawned_at<DESKTOP_SESSION_WM_WAIT_MS;
	}
	return false;
}

/*
 * A shell drawn over the boot menu would hide it; shells wait until it is
 * gone, or until it chose the desktop and stays up while one gets ready.
 */
static bool session_service_held(
	desktop_session*session,const desktop_session_service*service,uint64_t now
){
	if(service->id!=DESKTOP_SESSION_SERVICE_IMAGES&&
		service->id!=DESKTOP_SESSION_SERVICE_ASSISTIVE&&
		session_images_pending(session,now))return true;
	if(session_manager_pending(session,service,now))return true;
	if(service->id!=DESKTOP_SESSION_SERVICE_SHELL||session->menu_continued)return false;
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].id==DESKTOP_SESSION_SERVICE_BOOTMENU&&
			session->services[index].enabled)return true;
	return false;
}

static bool session_has_pending_shell(const desktop_session*session){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].id==DESKTOP_SESSION_SERVICE_SHELL&&
			session->services[index].enabled)return true;
	return false;
}

static int session_sync_multimon(desktop_session*session){
	static desktop_multimon_output outputs[DESKTOP_MULTIMON_MAX_DISPLAYS];
	size_t count;
	if(!session||!session->options){errno=EINVAL;return -1;}
	count=session->options->display_count;
	if(count>sizeof(outputs)/sizeof(outputs[0])){errno=E2BIG;return -1;}
	memset(outputs,0,sizeof(outputs));
	for(size_t index=0;index<count;index++){
		const desktop_session_display*display=&session->options->displays[index];
		desktop_multimon_output*output=&outputs[index];
		strncpy(output->key,display->key,sizeof(output->key)-1U);
		output->transport_index=session_display_transport(display);
		if(!output->key[0])snprintf(output->key,sizeof(output->key),"legacy:%u",output->transport_index);
		output->generation=display->attach_generation;
		output->geometry=display->geometry;
		output->workarea=display->workarea;
		output->logical_dpi=display->logical_dpi;
		output->physical_dpi=display->physical_dpi;
		output->ui_scale_milli=display->ui_scale_milli;
		output->font_scale_milli=display->font_scale_milli;
		output->workspace_count=DESKTOP_MULTIMON_MAX_WORKSPACES/2U;
		output->present=display->present;
	}
	return desktop_multimon_sync_outputs(&session->multimon,outputs,count);
}

static int session_output_presence(desktop_session*session,uint64_t now){
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*service=&session->services[index];
		if(service->id==DESKTOP_SESSION_SERVICE_IMAGES)continue;
		if((!session->options->displays[service->display_index].present||
			session->options->displays[service->display_index].relayout)&&!service->retired){
			service->retired=true,service->enabled=false;
			service->retire_deadline=now>UINT64_MAX-DESKTOP_SESSION_STOP_GRACE_MS?
				UINT64_MAX:now+DESKTOP_SESSION_STOP_GRACE_MS;
			if(service->running&&session_signal(session,service,SIGTERM)<0&&errno!=ESRCH)return -1;
		}
		if(!service->retired)continue;
		if(service->running){
			if(service->retire_deadline&&now>=service->retire_deadline){
				if(session_signal(session,service,SIGKILL)<0&&errno!=ESRCH)return -1;
				service->retire_deadline=0;
			}
			continue;
		}
		if(session->options->displays[service->display_index].present){
			service->retired=false;
			if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU)continue;
			service->enabled=true,service->failed=false;
			service->restart_count=0,service->restart_window_start=0;
			service->next_restart=0,service->retire_deadline=0;
		}
	}
	/* Retired above; each comes back once stopped, at the new size. */
	for(size_t index=0;index<session->options->display_count;index++)
		session->options->displays[index].relayout=false;
	return 0;
}

static int session_add_service(
	desktop_session*session,enum desktop_session_service_id id,
	size_t display_index,const char*name,const char*path
){
	desktop_session_service*service;
	int length;
	if(session->service_count>=session->service_capacity){errno=E2BIG;return -1;}
	service=&session->services[session->service_count++];
	*service=(desktop_session_service){
		.name=name,
		.path=path,
		.id=id,
		.display_index=display_index,
		.enabled=true,
	};
	/* Where the display's manager serves on the bus, which its shell is told. */
	length=snprintf(
		service->wm_path,sizeof(service->wm_path),WM_BUS_PREFIX "%u",
		session_display_transport(&session->options->displays[display_index])
	);
	if(length<0||(size_t)length>=sizeof(service->wm_path)){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static bool session_options_valid(const desktop_session_options*options){
	if(options->supervisor_pid<0||!options->display_count||
		options->display_count>options->display_capacity||
		(options->display_count&&!options->displays)||
		options->input_count>options->input_capacity||
		(options->input_count&&!options->inputs))return false;
	for(size_t index=0;index<options->display_count;index++){
		if(!options->displays[index].text[0]||
			options->displays[index].id==UINT32_MAX)return false;
		for(size_t previous=0;previous<index;previous++)
			if(options->displays[previous].id==options->displays[index].id)return false;
	}
	if(options->touchpad_output_set){
		bool primary=false,target=false;
		for(size_t index=0;index<options->display_count;index++){
			primary|=options->displays[index].transport_index==0;
			target|=options->displays[index].transport_index==options->touchpad_output;
		}
		if(!primary||!target||options->touchpad_output==0)return false;
	}
	for(size_t input=0;input<options->input_count;input++){
		bool found=false;
		if(!options->inputs[input].path||!options->inputs[input].path[0])return false;
		if(!options->inputs[input].display_bound)continue;
		for(size_t display=0;display<options->display_count;display++)
			if(options->displays[display].transport_index==options->inputs[input].display_id)found=true;
		if(!found)return false;
	}
	return true;
}

void desktop_session_destroy(desktop_session*session){
	if(!session)return;
	desktop_session_owner_watches_destroy(session);
	free(session->services);
	memset(session,0,sizeof(*session));
}

int desktop_session_update_displays(desktop_session*session){
	const desktop_session_options*options;
	desktop_session_service*services;
	size_t capacity,per_display,shared,previous;
	uint64_t now;
	if(!session||!(options=session->options)||session->stopping||
		options->display_count<session->display_count){errno=EINVAL;return -1;}
	if(session_now(session,&now)<0)return -1;
	per_display=2U+(options->no_assistive?0U:1U);
	shared=(options->no_notifications?0U:1U)+(options->no_images?0U:1U)+(options->bootmenu?1U:0U);
	if(options->display_count>(SIZE_MAX-shared)/per_display){errno=EOVERFLOW;return -1;}
	capacity=options->display_count*per_display+shared;
	if(capacity>SIZE_MAX/sizeof(*services)){errno=EOVERFLOW;return -1;}
	if(capacity>session->service_capacity){
		if(!(services=realloc(session->services,capacity*sizeof(*services))))return -1;
		session->services=services,session->service_capacity=capacity;
	}
	previous=session->service_count;
	for(size_t index=session->display_count;index<options->display_count;index++){
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,index,
			"window-manager","/bin/desktopd"
		)<0)goto fail;
		if(!options->no_assistive&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_ASSISTIVE,index,
			"assistive","/bin/desktopd"
		)<0)goto fail;
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_SHELL,index,
			"desktop-shell","/bin/desktopd"
		)<0)goto fail;
	}
	session->display_count=options->display_count;
	return session_output_presence(session,now);
fail:
	session->service_count=previous;
	return -1;
}

int desktop_session_sync_multimon(desktop_session*session){
	return session_sync_multimon(session);
}

int desktop_session_init(
	desktop_session*session,const desktop_session_options*options,
	const desktop_session_process_ops*process,
	const desktop_session_clock_ops*clock,void*opaque
){
	size_t displays,per_display,shared;
	int saved;
	if(!session||!options||!session_options_valid(options)||!process||!clock||
		(!process->spawn&&!process->spawn_delegated)||!process->wait||
		!process->signal_group||!clock->now_ms||!clock->sleep_ms){
		errno=EINVAL;
		return -1;
	}
	memset(session,0,sizeof(*session));
	session->options=options,session->process=process,session->clock=clock;
	session->backend_opaque=opaque;
	desktop_multimon_init(&session->multimon);
	desktop_multimon_set_migration_ops(&session->multimon,&session_migration_ops,session);
	session->window_validation_backend=gui_window_output_validate!=NULL;
	if(options->supervisor_pid>0){
		int length=snprintf(
			session->supervisor_pid,sizeof(session->supervisor_pid),"%lld",
			(long long)options->supervisor_pid
		);
		if(length<0||(size_t)length>=sizeof(session->supervisor_pid)){
			errno=EOVERFLOW;
			return -1;
		}
	}
	displays=options->display_count;
	per_display=2U+(options->no_assistive?0U:1U);
	shared=(options->no_notifications?0U:1U)+(options->no_images?0U:1U)+(options->bootmenu?1U:0U);
	if(displays>(SIZE_MAX-shared)/per_display){
		errno=EOVERFLOW;
		return -1;
	}
	session->service_capacity=displays*per_display+shared;
	if(!(session->services=calloc(
		session->service_capacity,sizeof(*session->services)
	)))return -1;
	/* imaged comes first so the managers and shells find it when they draw their first icons. */
	if(!options->no_images&&session_add_service(
		session,DESKTOP_SESSION_SERVICE_IMAGES,0,"imaged","/bin/desktopd"
	)<0)goto fail;
	for(size_t index=0;index<displays;index++){
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,index,
			"window-manager","/bin/desktopd"
		)<0)goto fail;
		if(index==0&&options->bootmenu&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_BOOTMENU,index,
			"bootmenu","/bin/bootmenu"
		)<0)goto fail;
		if(index==0&&!options->no_notifications&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_NOTIFICATIONS,index,
			"notificationd","/bin/desktopd"
		)<0)goto fail;
		if(!options->no_assistive&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_ASSISTIVE,index,
			"assistive","/bin/desktopd"
		)<0)goto fail;
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_SHELL,index,
			"desktop-shell","/bin/desktopd"
		)<0)goto fail;
	}
	session->display_count=displays;
	return 0;
fail:
	saved=errno;
	desktop_session_destroy(session);
	errno=saved;
	return -1;
}

int desktop_session_start(desktop_session*session){
	uint64_t now;
	if(!session||!session->options||session->started){errno=EINVAL;return -1;}
	if(session_now(session,&now)<0)return -1;
	session->started=true;
	if(session_output_presence(session,now)<0)return -1;
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->enabled||session_service_held(session,service,now))continue;
		if(session_spawn(session,service)<0){
			if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU)service->enabled=false;
			else if(session_schedule_restart(session,service,now)<0&&
				!session_has_children(session))return -1;
		}
	}
	return 0;
}

int desktop_session_reap(desktop_session*session){
	int status;
	pid_t pid;
	if(!session||!session->started){errno=EINVAL;return -1;}
	for(;;){
		pid=session->process->wait(session->backend_opaque,-1,&status,WNOHANG);
		if(pid==0)return 0;
		if(pid<0){
			if(errno==EINTR)continue;
			if(errno==ECHILD)return 0;
			return -1;
		}
		{
			desktop_session_service*service=session_service_for_pid(session,pid);
			pid_t leader;
			if(!service)continue;
			leader=service->pid;
			service->running=false,service->pid=0,service->last_status=status;
			/* What it said of holding the output went with it. */
			if(service->id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER)service->ready=false;
			service->pid=leader;
			if(session_signal(session,service,SIGKILL)<0&&errno!=ESRCH)session->result=session->result?:1;
			if(service->retired)continue;
			/* Whatever the menu's fate, the desktop comes next; it is not shown twice. */
			if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU){
				service->enabled=false;
				continue;
			}
			if(service->id==DESKTOP_SESSION_SERVICE_SHELL&&session->options->once){
				int code=session_status_code(status);
				service->enabled=false;
				if(code&&!session->result)session->result=code;
				if(!session_has_pending_shell(session))
					desktop_session_request_stop(session,SIGTERM);
				continue;
			}
			if(!session->stopping){
				uint64_t now;
				if(session_now(session,&now)<0)return -1;
				(void)session_schedule_restart(session,service,now);
			}
		}
	}
}

static int session_start_due(desktop_session*session,uint64_t now){
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->enabled||service->running||service->failed||now<service->next_restart||
			session_service_held(session,service,now))continue;
		if(session_spawn(session,service)<0){
			/* Without a menu the desktop still has to come up. */
			if(service->id==DESKTOP_SESSION_SERVICE_BOOTMENU)service->enabled=false;
			else if(session_schedule_restart(session,service,now)<0)return -1;
		}
	}
	return 0;
}

/* Ask the manager once it is ready, and again only while it has not answered. */
static void session_authorize(
	desktop_session*session,desktop_session_grant*grant,int(*authorize)(void*,const char*,pid_t),
	const desktop_session_service*wm,pid_t shell,uint64_t now
){
	int error;
	if(wm->pid==grant->authorized)return;
	/* Another manager process has not been asked yet. */
	if(wm->pid!=grant->asked){
		grant->asked=wm->pid,grant->after=0;
		grant->failures=0,grant->stopped=false;
	}
	if(grant->stopped||now<grant->after)return;
	if(!authorize(session->backend_opaque,wm->wm_path,shell)){
		grant->authorized=wm->pid;
		return;
	}
	error=errno;
	if(error!=EPERM&&error!=EACCES&&++grant->failures<DESKTOP_SESSION_AUTHORIZE_ATTEMPTS){
		grant->after=now+(500U<<(grant->failures-1U));
		return;
	}
	grant->stopped=true;
	aux_log(AUX_LOG_WARN,"desktop-session","%s: shell %d not authorized: %s",
		wm->wm_path,(int)shell,strerror(error));
}

static void session_bind_shells(desktop_session*session,uint64_t now){
	if(!session->process->authorize_shell&&!session->process->authorize_touchpad)return;
	for(size_t i=0;i<session->service_count;i++){
		desktop_session_service*shell=&session->services[i];
		unsigned shell_transport_index;
		if(shell->id!=DESKTOP_SESSION_SERVICE_SHELL||!shell->running||shell->retired)continue;
		shell_transport_index=session->options->displays[shell->display_index].transport_index;
		for(size_t j=0;j<session->service_count;j++){
			desktop_session_service*wm=&session->services[j];
			bool same_display,target_touchpad;
			if(wm->id!=DESKTOP_SESSION_SERVICE_WINDOW_MANAGER||
				!wm->running||wm->retired)continue;
			if(session->process->wm_ready&&!wm->ready){
				if(session->process->wm_ready(
					session->backend_opaque,wm->wm_path,wm->pid
				))wm->ready=true;
				else continue;
			}
			same_display=wm->display_index==shell->display_index;
			target_touchpad=session->options->touchpad_output_set&&
				shell_transport_index==0&&
				wm->display_index<session->options->display_count&&
				session->options->displays[wm->display_index].transport_index==
				session->options->touchpad_output;
			if(same_display){
				if(session->process->authorize_shell)session_authorize(
					session,&shell->shell_grant,session->process->authorize_shell,wm,shell->pid,now
				);
				continue;
			}
			if(target_touchpad&&session->process->authorize_touchpad)session_authorize(
				session,&shell->touchpad_grant,session->process->authorize_touchpad,wm,shell->pid,now
			);
		}
	}
}

int desktop_session_step(desktop_session*session){
	uint64_t now;
	if(!session||!session->started){errno=EINVAL;return -1;}
	if(desktop_session_reap(session)<0)return -1;
	if(session_now(session,&now)<0)return -1;
	{
		size_t changed=desktop_multimon_expire_moves(&session->multimon,now);
		changed+=desktop_multimon_release_dead_owners(&session->multimon);
		changed+=desktop_session_release_disconnected_windows(session);
		if(changed)(void)desktop_session_publish_multimon(session);
	}
	if(!session->stopping&&session_output_presence(session,now)<0)return -1;
	if(!session->stopping&&session_start_due(session,now)<0)return -1;
	if(!session->stopping)session_bind_shells(session,now);
	if(session->stopping&&!session_has_children(session))session->finished=true;
	return 0;
}

/* The boot menu chose the desktop: its shells start now, under the menu still shown. */
void desktop_session_continue_menu(desktop_session *session)
{
	if (session)
		session->menu_continued = true;
}

void desktop_session_request_stop(desktop_session*session,int signal_number){
	uint64_t now;
	if(!session||!session->started)return;
	if(signal_number<=0)signal_number=SIGTERM;
	if(!session->stopping){
		session->stopping=true,session->stop_signal=signal_number;
		if(session_now(session,&now)<0){
			session->result=session->result?:1;
			session->stop_deadline=0;
		}else session->stop_deadline=now>UINT64_MAX-DESKTOP_SESSION_STOP_GRACE_MS?
			UINT64_MAX:now+DESKTOP_SESSION_STOP_GRACE_MS;
		for(size_t index=0;index<session->service_count;index++)
			if(session->services[index].running&&session_signal(
				session,&session->services[index],signal_number
			)<0&&errno!=ESRCH)session->result=session->result?:1;
	}
}

int desktop_session_shutdown(desktop_session*session){
	uint64_t now,remaining;
	int status;
	pid_t pid;
	if(!session||!session->started){errno=EINVAL;return -1;}
	desktop_session_request_stop(session,SIGTERM);
	while(session_has_children(session)&&session->stop_deadline){
		if(desktop_session_reap(session)<0){session->result=session->result?:1;break;}
		if(!session_has_children(session))break;
		if(session_now(session,&now)<0){session->result=session->result?:1;break;}
		if(now>=session->stop_deadline)break;
		remaining=session->stop_deadline-now;
		if(session->clock->sleep_ms(
			session->backend_opaque,
			remaining<DESKTOP_SESSION_POLL_MS?(unsigned)remaining:DESKTOP_SESSION_POLL_MS
		)<0){session->result=session->result?:1;break;}
	}
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running){
			if(session_signal(session,&session->services[index],SIGKILL)<0&&errno!=ESRCH)
				session->result=session->result?:1;
		}
	for(;;){
		pid=session->process->wait(session->backend_opaque,-1,&status,0);
		if(pid<0){
			if(errno==EINTR)continue;
			if(errno==ECHILD)break;
			session->result=session->result?:1;
			break;
		}
		{
			desktop_session_service*service=session_service_for_pid(session,pid);
			if(service){
				service->running=false,service->pid=0,service->last_status=status;
				if(service->id==DESKTOP_SESSION_SERVICE_SHELL&&
					!service->retired&&session->options->once&&session->result==0)
					session->result=session_status_code(status);
			}
		}
	}
	for(size_t index=0;index<session->service_count;index++){
		session->services[index].running=false;
		session->services[index].pid=0;
	}
	session->finished=true;
	return session->result;
}

bool desktop_session_running(const desktop_session*session){
	return session&&session->started&&!session->finished;
}
