/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<errno.h>
#include<signal.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<sys/wait.h>

static desktop_session_service*session_service_for_pid(
	desktop_session*session,pid_t pid
){
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++)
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
	const desktop_session*session,enum desktop_session_service_id id,
	char**arguments
){
	const desktop_session_options*options=session->options;
	size_t count=0;
	if(id==DESKTOP_SESSION_SERVICE_WINDOW_MANAGER){
		count=session_add_arg(arguments,count,"/bin/window-manager");
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->display_count){
			count=session_add_arg(arguments,count,"--display");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->displays[0]);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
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
	}else if(id==DESKTOP_SESSION_SERVICE_NOTIFICATIONS){
		count=session_add_arg(arguments,count,"/bin/notificationd");
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->display_count){
			count=session_add_arg(arguments,count,"--display");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->displays[0]);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}else if(id==DESKTOP_SESSION_SERVICE_ASSISTIVE){
		count=session_add_arg(arguments,count,"/bin/assistive");
		if(count==SIZE_MAX)return SIZE_MAX;
		if(options->display_count){
			count=session_add_arg(arguments,count,"--display");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->displays[0]);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
	}else{
		count=session_add_arg(arguments,count,"/bin/desktop-shell");
		if(count==SIZE_MAX)return SIZE_MAX;
		for(size_t index=0;index<options->display_count;index++){
			count=session_add_arg(arguments,count,"--display");
			if(count==SIZE_MAX)return SIZE_MAX;
			count=session_add_arg(arguments,count,options->displays[index]);
			if(count==SIZE_MAX)return SIZE_MAX;
		}
		for(size_t index=0;index<options->input_count;index++){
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
	desktop_session*session,desktop_session_service*service,
	enum desktop_session_service_id id
){
	char*arguments[DESKTOP_SESSION_MAX_CHILD_ARGS];
	size_t count;
	pid_t pid;
	count=session_build_argv(session,id,arguments);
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
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++)
		if(session->services[index].running)return true;
	return false;
}

int desktop_session_init(
	desktop_session*session,const desktop_session_options*options,
	const desktop_session_process_ops*process,
	const desktop_session_clock_ops*clock,void*opaque
){
	if(!session||!options||!process||!clock||!process->spawn||!process->wait||
		!process->signal||!clock->now_ms||!clock->sleep_ms){
		errno=EINVAL;
		return -1;
	}
	memset(session,0,sizeof(*session));
	session->options=options,session->process=process,session->clock=clock;
	session->backend_opaque=opaque;
	session->services[DESKTOP_SESSION_SERVICE_WINDOW_MANAGER]=(desktop_session_service){
		.name="window-manager",
		.path="/bin/window-manager",
		.enabled=true,
	};
	session->services[DESKTOP_SESSION_SERVICE_NOTIFICATIONS]=(desktop_session_service){
		.name="notificationd",
		.path="/bin/notificationd",
		.enabled=!options->no_notifications,
	};
	session->services[DESKTOP_SESSION_SERVICE_ASSISTIVE]=(desktop_session_service){
		.name="assistive",
		.path="/bin/assistive",
		.enabled=!options->no_assistive,
	};
	session->services[DESKTOP_SESSION_SERVICE_SHELL]=(desktop_session_service){
		.name="desktop-shell",
		.path="/bin/desktop-shell",
		.enabled=true,
	};
	return 0;
}

int desktop_session_start(desktop_session*session){
	uint64_t now;
	if(!session||!session->options||session->started){errno=EINVAL;return -1;}
	if(session_now(session,&now)<0)return -1;
	session->started=true;
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->enabled)continue;
		if(session_spawn(session,service,(enum desktop_session_service_id)index)<0){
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
			if(service==&session->services[DESKTOP_SESSION_SERVICE_SHELL]&&
				session->options->once){
				session->result=session_status_code(status);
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
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++){
		desktop_session_service*service=&session->services[index];
		if(!service->enabled||service->running||service->failed||now<service->next_restart)
			continue;
		if(session_spawn(session,service,(enum desktop_session_service_id)index)<0){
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
		for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++)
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
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++)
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
				if(service==&session->services[DESKTOP_SESSION_SERVICE_SHELL]&&
					session->options->once&&session->result==0)
					session->result=session_status_code(status);
			}
		}
	}
	for(size_t index=0;index<DESKTOP_SESSION_SERVICE_COUNT;index++){
		session->services[index].running=false;
		session->services[index].pid=0;
	}
	session->finished=true;
	return session->result;
}

bool desktop_session_running(const desktop_session*session){
	return session&&session->started&&!session->finished;
}
