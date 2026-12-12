/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A session runs in a scope esysmgr makes and owns. sshd names the
 * authenticated user, joins the child to the scope before exec, and uses
 * the scope to signal and wait for everything that session left behind.
 * Standalone sshd, with no service manager to ask, keeps sessions in its
 * own process tree only and never touches the kernel cgroup interface.
 */
#include"sshd.h"
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus.h>

#define SESSIONS_BUS "/system/esysmgr/sessions"

bool ssh_group_proc_service(const char*text){
	const char*at;
	if(!text||!*text)return true;
	if(!(at=strstr(text,"0::")))return true;
	at+=3;
	return !strncmp(at,"/system",7)&&(at[7]==0||at[7]=='/'||at[7]=='\n');
}

static bool group_self_service(void){
	char text[256];
	ssize_t n;
	int fd=open("/proc/self/cgroup",O_RDONLY|O_CLOEXEC);
	if(fd<0)return true;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	if(n<=0)return true;
	text[n]=0;
	return ssh_group_proc_service(text);
}

bool ssh_group_standalone_allowed(int error,bool from_server,bool in_service){
	if(from_server||in_service)return false;
	return error==ENOENT||error==ENOTCONN||error==ECONNREFUSED;
}

static uint64_t group_now(void){
	struct timespec time;
	clock_gettime(CLOCK_BOOTTIME,&time);
	return (uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
}

static int group_call(const char*path,const char*method,ipcbus_value*args,
	ipcbus_result*result,int*bus_out,bool*from_server){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	*bus_out=-1;
	if(from_server)*from_server=false;
	result->timeout_ms=5000;
	int r=ipcbus_call_method(bus,path,method,args,result);
	if(r<0){
		int saved=errno;
		ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	if(result->status){
		if(from_server)*from_server=true;
		errno=result->status<0?-result->status:result->status;
		ipcbus_result_release(bus,result);
		ipcbus_destroy(bus);
		return -1;
	}
	*bus_out=bus;
	return 0;
}

static void group_result_release(ipcbus_result*result,int*bus){
	if(*bus>=0){
		ipcbus_result_release(*bus,result);
		ipcbus_destroy(*bus);
		*bus=-1;
	}
}

static bool group_empty(const sshgroup*g){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int bus=-1;
	bool empty=false,populated=true;
	if(!g->scoped||!args)goto out;
	ipcbus_value_set(args,"scope",ipcbus_value_int((int64_t)g->scope));
	if(!group_call(SESSIONS_BUS,"State",args,&result,&bus,NULL)&&
	   ipcbus_view_bool(ipcbus_view_get(result.value,"populated"),&populated))
		empty=!populated;
out:
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return empty;
}

typedef struct group_wait{
	uint64_t scope;
	bool changed,closed;
}group_wait;

static void group_changed(int bus,int sub,const ipcbus_message*message,void*data){
	group_wait*wait=data;
	int64_t scope;
	(void)bus;(void)sub;
	if(message->type==IPCBUS_MSG_HANGUP)wait->closed=true;
	if(message->type==IPCBUS_MSG_LOST)wait->changed=true;
	if(message->type==IPCBUS_MSG_EVENT&&
	   ipcbus_view_int(ipcbus_view_get(message->value,"scope"),&scope)&&
	   (uint64_t)scope==wait->scope)wait->changed=true;
}

static bool group_wait_empty(const sshgroup*g,unsigned timeout_ms){
	uint64_t deadline=group_now()+timeout_ms;
	group_wait wait={.scope=g->scope};
	bool empty=false;
	int bus;
	if(!g->scoped)return true;
	if((bus=ipcbus_create())<0)return false;
	/* Subscribe before the snapshot so an empty transition cannot be missed. */
	if(ipcbus_subscribe(bus,SESSIONS_BUS,"Changed",group_changed,&wait)<0)goto out;
	empty=group_empty(g);
	while(!empty&&!wait.closed){
		uint64_t now=group_now();
		if(now>=deadline)break;
		if(ipcbus_poll(bus,(int)(deadline-now))<0&&errno!=EINTR)break;
		if(wait.changed){
			wait.changed=false;
			empty=group_empty(g);
		}
	}
out:
	ipcbus_destroy(bus);
	return empty;
}

static int group_value(ipcbus_value**value){
	*value=ipcbus_value_map();
	if(!*value){
		errno=ENOMEM;
		return -1;
	}
	return 0;
}

int ssh_group_create(sshgroup*g,uid_t user){
	ipcbus_value*args;
	ipcbus_result result={0};
	int bus=-1,error;
	bool from_server=false;
	int64_t scope;
	if(!g)return -1;
	g->scope=0;
	g->pgid=0;
	g->scoped=false;
	if(group_value(&args))return -1;
	ipcbus_value_set(args,"user",ipcbus_value_int(user));
	ipcbus_value_set(args,"leader",ipcbus_value_int(0));
	if(group_call(SESSIONS_BUS,"CreateScope",args,&result,&bus,&from_server)){
		error=errno;
		ipcbus_value_free(args);
		if(ssh_group_standalone_allowed(error,from_server,group_self_service()))return 0;
		errno=error;
		return -1;
	}
	if(!ipcbus_view_int(ipcbus_view_get(result.value,"scope"),&scope)||scope<=0){
		ipcbus_value_free(args);
		group_result_release(&result,&bus);
		errno=EPROTO;
		return -1;
	}
	g->scope=(uint64_t)scope;
	g->scoped=true;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return 0;
}

/* Puts pid, or the caller when it is 0, into the scope. */
static int group_attach(sshgroup*g,pid_t pid){
	ipcbus_value*args;
	ipcbus_result result={0};
	int bus=-1,r=-1;
	if(!g||!g->scoped)return 0;
	if(group_value(&args))return -1;
	ipcbus_value_set(args,"scope",ipcbus_value_int((int64_t)g->scope));
	if(pid)ipcbus_value_set(args,"pid",ipcbus_value_int(pid));
	if(!group_call(SESSIONS_BUS,"Join",args,&result,&bus,NULL))r=0;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return r;
}

int ssh_group_join(sshgroup*g){
	return group_attach(g,0);
}

int ssh_group_attach(sshgroup*g,pid_t pid){
	return pid>0?group_attach(g,pid):-1;
}

int ssh_group_signal(sshgroup*g,int sig){
	ipcbus_value*args;
	ipcbus_result result={0};
	int bus=-1,r=-1;
	if(!g){errno=EINVAL;return -1;}
	if(!g->scoped){
		int r;
		if(g->pgid<=0){errno=ESRCH;return -1;}
		r=kill(-g->pgid,sig);
		if(r<0&&errno==ESRCH)g->pgid=0;
		return r;
	}
	if(group_value(&args))return -1;
	ipcbus_value_set(args,"scope",ipcbus_value_int((int64_t)g->scope));
	ipcbus_value_set(args,"signal",ipcbus_value_int(sig));
	if(!group_call(SESSIONS_BUS,"Signal",args,&result,&bus,NULL))r=0;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return r;
}

void ssh_group_stop(sshgroup*g){
	if(!g)return;
	(void)ssh_group_signal(g,SIGHUP);
	(void)ssh_group_signal(g,SIGCONT);
	if(g->scoped)(void)group_wait_empty(g,100);
	else for(unsigned i=0;g->pgid>0&&i<10;i++){
		if(kill(-g->pgid,0)<0&&errno==ESRCH){g->pgid=0;return;}
		usleep(10000);
	}
	(void)ssh_group_signal(g,SIGKILL);
}

void ssh_group_free(sshgroup*g){
	ipcbus_value*args;
	ipcbus_result result={0};
	int bus=-1;
	if(!g||!g->scoped)return;
	if(group_wait_empty(g,500)&&!group_value(&args)){
		ipcbus_value_set(args,"scope",ipcbus_value_int((int64_t)g->scope));
		(void)group_call(SESSIONS_BUS,"Remove",args,&result,&bus,NULL);
		ipcbus_value_free(args);
		group_result_release(&result,&bus);
	}
	g->scope=0;
	g->scoped=false;
}
