/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<unistd.h>

enum fault{NONE,TRANSPORT,NEGATIVE,MALFORMED,TIMEOUT};
static enum fault injected;
static char path[128];
static unsigned deaths,passed,failed;
static bool echo_done,echo_pending;
static int watched=-1;
static ipcbus_call*delayed;

static void check(bool ok,const char*name){
	printf("ipcbus death: %s: %s\n",ok?"PASS":"FAIL",name);
	if(ok)passed++;else failed++;
}

extern int __real_ipcbus_sys_call(int bus,struct ipcbus_call_args*args);
extern int __real_ipcbus_sys_call_async(int bus,const struct ipcbus_call_args*args);

static bool owner_list(const struct ipcbus_call_args*args){
	return !strcmp((const char*)(uintptr_t)args->path,"/bus")&&
		!strcmp((const char*)(uintptr_t)args->name,"List");
}

int __wrap_ipcbus_sys_call(int bus,struct ipcbus_call_args*args){
	if(owner_list(args)&&injected!=NONE){
		if(injected==NEGATIVE||injected==MALFORMED){
			args->status=injected==NEGATIVE?-EIO:0;
			args->reply_off=IPCBUS_OFF_NONE;
			args->reply_len=0;
			return 0;
		}
		errno=injected==TIMEOUT?ETIMEDOUT:ENOMEM;
		return -1;
	}
	return __real_ipcbus_sys_call(bus,args);
}

int __wrap_ipcbus_sys_call_async(int bus,const struct ipcbus_call_args*args){
	if(!owner_list(args)||injected==NONE)return __real_ipcbus_sys_call_async(bus,args);
	if(injected==TRANSPORT){errno=ENOMEM;return -1;}
	struct ipcbus_call_args redirected=*args;
	redirected.path=(uintptr_t)path;
	redirected.name=(uintptr_t)"Fault";
	return __real_ipcbus_sys_call_async(bus,&redirected);
}

static void gone(void*data){(void)data;deaths++;}

static int method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;(void)msg;
	if(data&&injected==TIMEOUT){delayed=ipcbus_defer(call);return 0;}
	return data&&injected==NEGATIVE?-EIO:0;
}

static void echoed(int bus,int handle,const ipcbus_message*msg,void*data){
	(void)bus;(void)handle;(void)data;
	echo_done=!msg->error&&!msg->status;
	echo_pending=ipcbus_death_status(watched)==EINPROGRESS;
}

static uint64_t millis(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static int settled(int bus,int link){
	uint64_t end=millis()+1000;
	int status;
	do{
		if(ipcbus_poll(bus,10)<0)return errno;
		status=ipcbus_death_status(link);
	}while(status==EINPROGRESS&&millis()<end);
	return status;
}

int main(void){
	int bus=ipcbus_create();
	snprintf(path,sizeof(path),"/test/ipcbus-death/%d",getpid());
	check(bus>=0,"open owner lookup test bus");
	if(bus<0)return 1;
	int member=ipcbus_create_method(bus,path,"Alive",method,NULL);
	int fault=ipcbus_create_method(bus,path,"Fault",method,&injected);
	check(member>=0&&fault>=0,"publish List failure fixture");
	if(member<0||fault<0)goto out;
	for(injected=TRANSPORT;injected<=TIMEOUT;injected++){
		int link=ipcbus_link_to_death(bus,path,"Alive",ipcbus_bus_id(bus),gone,NULL);
		check(link<0&&errno==EAGAIN&&!deaths,"synchronous List failure is unknown, never death");
		if(link>=0)ipcbus_unlink_to_death(link);
	}
	injected=NONE;
	int link=ipcbus_link_to_death_async(bus,path,"Alive",ipcbus_bus_id(bus),gone,NULL);
	check(link>=0&&settled(bus,link)==0&&!deaths,"asynchronous lookup confirms the lifetime owner");
	if(link<0)goto out;
	for(injected=TRANSPORT;injected<=TIMEOUT;injected++){
		int status=ipcbus_death_refresh(link);
		check(status==(injected==TRANSPORT?EAGAIN:EINPROGRESS),"List refresh does not block its event loop");
		int timeout=ipcbus_timeout(bus);
		check(injected==TRANSPORT||(timeout>=0&&timeout<=100),"owner lookup has a short bounded deadline");
		if(injected==TIMEOUT){
			echo_done=echo_pending=false;
			watched=link;
			int echo=ipcbus_call_method_async(bus,path,"Alive",NULL,500,echoed,NULL);
			uint64_t end=millis()+1000;
			while(!echo_done&&millis()<end)ipcbus_poll(bus,0);
			check(echo>=0&&echo_done&&echo_pending,"unrelated call completes while List still waits");
		}
		check(settled(bus,link)==EAGAIN&&!deaths,"failed List preserves the lease");
		if(delayed){ipcbus_reply(delayed,-ECANCELED,NULL);delayed=NULL;}
		enum fault saved=injected;
		injected=NONE;
		ipcbus_death_refresh(link);
		check(settled(bus,link)==0&&!deaths,"same owner recovers after unknown");
		injected=saved;
	}
	injected=NONE;
	ipcbus_close(member);
	check(settled(bus,link)==ESRCH&&deaths==1,"confirmed member loss cleans up exactly once");
	ipcbus_unlink_to_death(link);
	link=ipcbus_link_to_death_async(bus,path,"Alive",ipcbus_bus_id(bus),gone,NULL);
	check(link>=0&&settled(bus,link)==ESRCH&&deaths==2,"successful List absence establishes death");
	ipcbus_unlink_to_death(link);
out:
	injected=NONE;
	ipcbus_destroy(bus);
	printf("ipcbus death: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
