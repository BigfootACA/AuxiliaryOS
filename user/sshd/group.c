/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<ipcbus.h>

#define CGROUP_BUS "/kernel/cgroup"

static void group_event(int bus,int sub,const ipcbus_message*msg,void*priv){
	(void)bus;(void)sub;(void)msg;(void)priv;
}

static uint64_t group_now(void){
	struct timespec time;
	clock_gettime(CLOCK_BOOTTIME,&time);
	return (uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
}

static int group_call(const char*method,ipcbus_value*args,
	ipcbus_result*result,int*bus_out){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	*bus_out=-1;
	result->timeout_ms=5000;
	int r=ipcbus_call_method(bus,CGROUP_BUS,method,args,result);
	if(r<0){
		int saved=errno;
		ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	if(result->status){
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

static int group_empty(const char*path){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result result={0};
	int bus=-1;
	bool empty=false;
	if(!args)return 0;
	ipcbus_value_set(args,"group",ipcbus_value_string(path));
	if(!group_call("State",args,&result,&bus)){
		bool populated=true;
		if(ipcbus_view_bool(ipcbus_view_get(result.value,"populated"),
		   &populated))empty=!populated;
	}
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return empty;
}

static void group_wait_empty(const char*path,unsigned timeout_ms){
	int bus=ipcbus_create(),sub;
	uint64_t deadline=group_now()+timeout_ms;
	if(bus<0)return;
	sub=ipcbus_subscribe(bus,CGROUP_BUS,"Events",group_event,NULL);
	if(sub<0)goto out;
	while(!group_empty(path)){
		uint64_t now=group_now();
		struct pollfd pfd={.fd=bus,.events=POLLIN};
		int wait;
		if(now>=deadline)break;
		wait=(int)(deadline-now);
		if(poll(&pfd,1,wait)<0&&errno!=EINTR)break;
		if(pfd.revents&POLLIN&&ipcbus_poll(bus,0)<0&&errno!=EINTR)break;
	}
	ipcbus_close(sub);
out:
	ipcbus_destroy(bus);
}

static int group_value(ipcbus_value**value){
	*value=ipcbus_value_map();
	if(!*value){
		errno=ENOMEM;
		return -1;
	}
	return 0;
}

int ssh_group_create(sshgroup*g){
	static unsigned serial;
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int bus=-1;
	const char*parent;
	char name[64];
	int r=-1;
	if(!g)return -1;
	g->path[0]=0;
	args=ipcbus_value_map();
	if(!args)return -1;
	if(group_call("Self",args,&result,&bus))goto out;
	parent=ipcbus_view_string(ipcbus_view_get(result.value,"group"),NULL);
	if(!parent||strlcpy(g->path,parent,sizeof(g->path))>=sizeof(g->path)){
		errno=ENAMETOOLONG;
		goto out;
	}
	group_result_release(&result,&bus);
	ipcbus_value_free(args);
	if(group_value(&args))goto fail;
	if(snprintf(name,sizeof(name),"ssh-%d-%u",getpid(),++serial)>=
	   (int)sizeof(name))goto fail;
	ipcbus_value_set(args,"parent",ipcbus_value_string(g->path));
	ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(group_call("Create",args,&result,&bus))goto fail;
	parent=ipcbus_view_string(ipcbus_view_get(result.value,"group"),NULL);
	if(!parent||strlcpy(g->path,parent,sizeof(g->path))>=sizeof(g->path)){
		errno=ENAMETOOLONG;
		goto fail;
	}
	r=0;
	goto out;
fail:
	g->path[0]=0;
out:
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return r;
}

int ssh_group_join(sshgroup*g){
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int bus=-1;
	int r=-1;
	if(!g||!g->path[0])return -1;
	if(group_value(&args))return -1;
	ipcbus_value_set(args,"group",ipcbus_value_string(g->path));
	if(!group_call("Join",args,&result,&bus))r=0;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return r;
}

int ssh_group_signal(sshgroup*g,int sig){
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int bus=-1;
	int r=-1;
	if(!g||!g->path[0])return -1;
	if(group_value(&args))return -1;
	ipcbus_value_set(args,"group",ipcbus_value_string(g->path));
	ipcbus_value_set(args,"signal",ipcbus_value_int(sig));
	if(!group_call("Signal",args,&result,&bus))r=0;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
	return r;
}

void ssh_group_stop(sshgroup*g){
	if(!g||!g->path[0])return;
	(void)ssh_group_signal(g,SIGHUP);
	(void)ssh_group_signal(g,SIGCONT);
	(void)ssh_group_signal(g,SIGKILL);
}

void ssh_group_free(sshgroup*g){
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int bus=-1;
	if(!g||!g->path[0])return;
	if(group_value(&args))return;
	ipcbus_value_set(args,"group",ipcbus_value_string(g->path));
	group_wait_empty(g->path,500);
	if(group_empty(g->path)){
		ipcbus_value_free(args);
		if(group_value(&args))return;
		ipcbus_value_set(args,"group",ipcbus_value_string(g->path));
		(void)group_call("Remove",args,&result,&bus);
	}
	g->path[0]=0;
	ipcbus_value_free(args);
	group_result_release(&result,&bus);
}
