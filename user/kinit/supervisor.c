/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"supervisor.h"
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<sys/wait.h>

static int supervisor_status_code(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static uint64_t supervisor_retry_at(uint64_t now,unsigned delay){
	if(UINT64_MAX-now<delay)return UINT64_MAX;
	return now+delay;
}

static int supervisor_start_service(
	kinit_supervisor*supervisor,kinit_supervisor_service*service,
	uint64_t now,unsigned delay,unsigned started_flag,unsigned failed_flag,
	int*event_error,kinit_supervisor_event*event
){
	pid_t pid;
	if(service->pid>0||now<service->retry_at)return 0;
	errno=0;
	pid=supervisor->ops->spawn(
		supervisor->opaque,service->path,service->argv
	);
	if(pid<=0){
		*event_error=errno?:EAGAIN;
		event->flags|=failed_flag;
		service->retry_at=supervisor_retry_at(now,delay);
		return -1;
	}
	service->pid=pid,service->retry_at=0;
	event->flags|=started_flag;
	return 0;
}

static void supervisor_child_exit(
	kinit_supervisor_service*service,int status,uint64_t now,unsigned delay,
	unsigned flag,int*event_status,kinit_supervisor_event*event
){
	int code=supervisor_status_code(status);
	service->pid=0,service->last_status=code;
	service->retry_at=supervisor_retry_at(now,delay);
	*event_status=code,event->flags|=flag;
}

static void supervisor_reap(
	kinit_supervisor*supervisor,uint64_t now,kinit_supervisor_event*event
){
	int status;
	pid_t pid;
	for(;;){
		pid=supervisor->ops->wait(
			supervisor->opaque,-1,&status,WNOHANG
		);
		if(pid>0){
			if(pid==supervisor->getty.pid)supervisor_child_exit(
				&supervisor->getty,status,now,KINIT_GETTY_RESTART_MS,
				KINIT_EVENT_GETTY_EXITED,&event->getty_status,event
			);
			else if(pid==supervisor->desktop.pid)supervisor_child_exit(
				&supervisor->desktop,status,now,KINIT_DESKTOP_RESTART_MS,
				KINIT_EVENT_DESKTOP_EXITED,&event->desktop_status,event
			);
			else event->adopted_reaped++;
			continue;
		}
		if(!pid)return;
		if(errno==EINTR)continue;
		if(errno!=ECHILD){
			event->flags|=KINIT_EVENT_WAIT_FAILED;
			event->wait_error=errno?:EIO;
		}
		return;
	}
}

int kinit_supervisor_init(
	kinit_supervisor*supervisor,const kinit_supervisor_ops*ops,void*opaque,
	char*const getty_argv[],char*const desktop_argv[]
){
	if(!supervisor||!ops||!ops->spawn||!ops->wait||!ops->now_ms||
		!getty_argv||!getty_argv[0]||!desktop_argv||!desktop_argv[0]){
		errno=EINVAL;
		return -1;
	}
	memset(supervisor,0,sizeof(*supervisor));
	supervisor->ops=ops,supervisor->opaque=opaque;
	supervisor->getty.path="/sbin/getty";
	supervisor->getty.argv=getty_argv;
	supervisor->desktop.path="/bin/desktop-session";
	supervisor->desktop.argv=desktop_argv;
	return 0;
}

int kinit_supervisor_step(
	kinit_supervisor*supervisor,bool desktop_available,
	kinit_supervisor_event*event
){
	uint64_t now;
	if(!supervisor||!supervisor->ops||!event){errno=EINVAL;return -1;}
	memset(event,0,sizeof(*event));
	if(supervisor->ops->now_ms(supervisor->opaque,&now)<0)return -1;
	supervisor_reap(supervisor,now,event);
	(void)supervisor_start_service(
		supervisor,&supervisor->getty,now,KINIT_GETTY_RESTART_MS,
		KINIT_EVENT_GETTY_STARTED,KINIT_EVENT_GETTY_START_FAILED,
		&event->getty_error,event
	);
	if(desktop_available)(void)supervisor_start_service(
		supervisor,&supervisor->desktop,now,KINIT_DESKTOP_RESTART_MS,
		KINIT_EVENT_DESKTOP_STARTED,KINIT_EVENT_DESKTOP_START_FAILED,
		&event->desktop_error,event
	);
	return 0;
}
