/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<gui/wm-protocol.h>
#include<errno.h>
#include<signal.h>
#include<limits.h>
#include<stdio.h>
#include<stdint.h>
#include<string.h>
#include<sys/wait.h>

static desktop_session_service*session_service_for_pid(
	desktop_session*session,pid_t pid
){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running&&session->services[index].pid==pid)
			return &session->services[index];
	return NULL;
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
	char**arguments,size_t count,const char*argument
){
	if(count>=DESKTOP_SESSION_MAX_CHILD_ARGS-1)return SIZE_MAX;
	arguments[count]=(char*)argument;
	return count+1;
}

static size_t session_build_argv(
	const desktop_session*session,const desktop_session_service*service,
	char**arguments
){
	const desktop_session_options*options=session->options;
	const char*display=options->display_count?
		options->displays[service->display_index]:"0";
	unsigned display_id=options->display_count?
		options->display_ids[service->display_index]:0;
	size_t count=0;
	if(service->id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER){
		count=session_add_arg(arguments,count,"/bin/window-manager");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--socket");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,service->socket_path);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--mode");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->mode);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--nav");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->nav);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--dpi");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->dpi);
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->cutout[0]){
			count=session_add_arg(arguments,count,"--cutout");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->cutout);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}else if(service->id==DESKTOP_SESSION_SERVICE_NOTIFICATIONS){
		count=session_add_arg(arguments,count,"/bin/notificationd");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
	}else if(service->id==DESKTOP_SESSION_SERVICE_ASSISTIVE){
		count=session_add_arg(arguments,count,"/bin/assistive");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
	}else{
		count=session_add_arg(arguments,count,"/bin/desktop-shell");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--display");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,display);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--socket");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,service->socket_path);
		if(count==SIZE_MAX)return SIZE_MAX;
		for(size_t index=0;index<options->input_count;index++){
			if(options->input_display_bound[index]&&
				options->input_display_ids[index]!=display_id)continue;
			count=session_add_arg(
				arguments,count,
				options->input_display_bound[index]?"--input-display":"--input"
			);
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->inputs[index]);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		count=session_add_arg(arguments,count,"--mode");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->mode);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--theme");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->theme);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--nav");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->nav);
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,"--dpi");
		if(count==SIZE_MAX)return SIZE_MAX;
		count=session_add_arg(arguments,count,options->dpi);
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->cutout[0]){
			count=session_add_arg(arguments,count,"--cutout");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->cutout);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		if(options->once){
			count=session_add_arg(arguments,count,"--once");
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}
	arguments[count]=NULL;
	return count;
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
	if(service->restart_count>=DESKTOP_SESSION_RESTART_LIMIT){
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
	service->next_restart=now+delay;
	return 0;
}

static int session_spawn(
	desktop_session*session,desktop_session_service*service
){
	char*arguments[DESKTOP_SESSION_MAX_CHILD_ARGS];
	size_t count;
	pid_t pid;
	count=session_build_argv(session,service,arguments);
	if(count==SIZE_MAX){errno=E2BIG;return -1;}
	pid=session->process->spawn(
		session->backend_opaque,service->path,arguments
	);
	if(pid<=0){
		if(!errno)errno=EAGAIN;
		return -1;
	}
	service->pid=pid,service->running=true,service->next_restart=0;
	return 0;
}

static bool session_has_children(const desktop_session*session){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].running)return true;
	return false;
}

static bool session_has_pending_shell(const desktop_session*session){
	for(size_t index=0;index<session->service_count;index++)
		if(session->services[index].id==DESKTOP_SESSION_SERVICE_SHELL&&
			session->services[index].enabled)return true;
	return false;
}

static int session_add_service(
	desktop_session*session,enum desktop_session_service_id id,
	size_t display_index,const char*name,const char*path
){
	desktop_session_service*service;
	int length;
	if(session->service_count>=DESKTOP_SESSION_MAX_SERVICES){errno=E2BIG;return -1;}
	service=&session->services[session->service_count++];
	*service=(desktop_session_service){
		.name=name,
		.path=path,
		.id=id,
		.display_index=display_index,
		.enabled=true,
	};
	if(display_index==0)
		length=snprintf(service->socket_path,sizeof(service->socket_path),"%s",WM_SOCKET_DEFAULT);
	else length=snprintf(
		service->socket_path,sizeof(service->socket_path),"%s.%u",
		WM_SOCKET_DEFAULT,session->options->display_ids[display_index]
	);
	if(length<0||(size_t)length>=sizeof(service->socket_path)){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static bool session_options_valid(const desktop_session_options*options){
	if(options->display_count>DESKTOP_SESSION_MAX_DISPLAYS||
		options->input_count>DESKTOP_SESSION_MAX_INPUTS)return false;
	for(size_t index=0;index<options->display_count;index++){
		if(options->display_ids[index]>=WINDOW_DEVICE_MAX)return false;
		for(size_t previous=0;previous<index;previous++)
			if(options->display_ids[previous]==options->display_ids[index])return false;
	}
	for(size_t input=0;input<options->input_count;input++){
		bool found=!options->display_count&&options->input_display_ids[input]==0;
		if(!options->input_display_bound[input])continue;
		for(size_t display=0;display<options->display_count;display++)
			if(options->display_ids[display]==options->input_display_ids[input])found=true;
		if(!found)return false;
	}
	return true;
}

int desktop_session_init(
	desktop_session*session,const desktop_session_options*options,
	const desktop_session_process_ops*process,
	const desktop_session_clock_ops*clock,void*opaque
){
	if(!session||!options||!session_options_valid(options)||!process||!clock||
		!process->spawn||!process->wait||
		!process->signal||!clock->now_ms||!clock->sleep_ms){
		errno=EINVAL;
		return -1;
	}
	memset(session,0,sizeof(*session));
	session->options=options,session->process=process,session->clock=clock;
	session->backend_opaque=opaque;
	for(size_t index=0;index<(options->display_count?:1);index++){
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_WINDOW_MANAGER,index,
			"window-manager","/bin/window-manager"
		)<0)return -1;
		if(index==0&&!options->no_notifications&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_NOTIFICATIONS,index,
			"notificationd","/bin/notificationd"
		)<0)return -1;
		if(!options->no_assistive&&session_add_service(
			session,DESKTOP_SESSION_SERVICE_ASSISTIVE,index,
			"assistive","/bin/assistive"
		)<0)return -1;
		if(session_add_service(
			session,DESKTOP_SESSION_SERVICE_SHELL,index,
			"desktop-shell","/bin/desktop-shell"
		)<0)return -1;
	}
	return 0;
}

int desktop_session_start(desktop_session*session){
	uint64_t now;
	if(!session||!session->options||session->started){errno=EINVAL;return -1;}
	if(session_now(session,&now)<0)return -1;
	session->started=true;
	for(size_t index=0;index<session->service_count;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->enabled)continue;
		if(session_spawn(session,service)<0){
			if(session_schedule_restart(session,service,now)<0&&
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
			if(!service)continue;
			service->running=false,service->pid=0,service->last_status=status;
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
		if(!service->enabled||service->running||service->failed||now<service->next_restart)
			continue;
		if(session_spawn(session,service)<0){
			if(session_schedule_restart(session,service,now)<0)return -1;
		}
	}
	return 0;
}

int desktop_session_step(desktop_session*session){
	uint64_t now;
	if(!session||!session->started){errno=EINVAL;return -1;}
	if(desktop_session_reap(session)<0)return -1;
	if(session_now(session,&now)<0)return -1;
	if(!session->stopping&&session_start_due(session,now)<0)return -1;
	if(session->stopping&&!session_has_children(session))session->finished=true;
	return 0;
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
			if(session->services[index].running&&session->process->signal(
				session->backend_opaque,session->services[index].pid,signal_number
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
			if(session->process->signal(
				session->backend_opaque,session->services[index].pid,SIGKILL
			)<0&&errno!=ESRCH)session->result=session->result?:1;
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
					session->options->once&&session->result==0)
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
