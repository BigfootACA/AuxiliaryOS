/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"service.h"

static volatile sig_atomic_t stopping;
static int stop_pipe[2]={-1,-1};

static void stop(int sig){
	(void)sig;
	stopping=1;
	if(stop_pipe[1]>=0){
		char byte=1;
		(void)!write(stop_pipe[1],&byte,1);
	}
}

static int env_fd(const char*name){
	const char*value=getenv(name);
	char*end;
	if(!value||!*value)return -1;
	long fd=strtol(value,&end,10);
	return *end||fd<3||fd>INT_MAX?-1:(int)fd;
}

int hw_serve(int(*publish)(hw_service*)){
	hw_service s={.bus=-1,.backend=-1};
	int fd=env_fd("ESYSMGR_BUS_FD"),ready=env_fd("ESYSMGR_STARTUP_FD");
	int err=EINVAL;
	if(pipe2(stop_pipe,O_CLOEXEC|O_NONBLOCK)<0){err=errno;goto out;}
	if(fd<0||ready<0||fd==ready)goto out;
	s.bus=ipcbus_import(fd);
	close(fd);
	if(s.bus<0||(s.backend=ipcbus_create())<0){err=errno;goto out;}
	if(signal(SIGTERM,stop)==SIG_ERR||signal(SIGINT,stop)==SIG_ERR){err=errno;goto out;}
	if((err=publish(&s)))goto out;
	if(write(ready,"OK\n",3)!=3){err=errno?:EIO;goto out;}
	close(ready);
	while(!stopping){
		struct pollfd fds[2]={
			{.fd=s.bus,.events=POLLIN},
			{.fd=stop_pipe[0],.events=POLLIN},
		};
		int timeout=ipcbus_timeout(s.bus);
		int r=poll(fds,2,timeout);
		if(r<0){
			if(errno==EINTR)continue;
			err=errno;
			break;
		}
		if(fds[1].revents&(POLLIN|POLLHUP|POLLERR))break;
		if(ipcbus_poll(s.bus,0)<0&&errno!=EINTR){err=errno;break;}
	}
out:
	if(stop_pipe[0]>=0)close(stop_pipe[0]);
	if(stop_pipe[1]>=0)close(stop_pipe[1]);
	if(s.backend>=0)ipcbus_destroy(s.backend);
	if(s.bus>=0)ipcbus_destroy(s.bus);
	if(err)fprintf(stderr,"service: %s\n",strerror(err));
	return err?1:0;
}

int hw_method(hw_service*s,const char*path,const char*name,mode_t mode,ipcbus_method_cb cb,void*data){
	if(ipcbus_set_mode(s->bus,mode)<0||ipcbus_create_method(s->bus,path,name,cb,data)<0)return errno;
	return 0;
}

int hw_reply(int bus,ipcbus_call*call,int rc,ipcbus_result*result){
	int status=rc<0?-errno:result->status;
	if(status>=0){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		int e=result->value.at?ipcbus_write_view(&w,result->value):ipcbus_write_null(&w);
		status=e?-e:ipcbus_reply_writer(call,status,&w)<0?-errno:0;
		ipcbus_writer_fini(&w);
	}
	ipcbus_result_release(bus,result);
	return status;
}

int hw_call(int bus,ipcbus_call*call,const ipcbus_message*message,
	const char*path,const char*name,ipcbus_view args){
	ipcbus_result result={0};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	int err=args.at?ipcbus_write_view(&w,args):ipcbus_write_null(&w);
	int rc=err?-1:ipcbus_call_method_writer(bus,path,name,&w,&result);
	int status=err?-err:hw_reply(bus,call,rc,&result);
	(void)message;
	ipcbus_writer_fini(&w);
	return status;
}

int hw_read(int bus,ipcbus_call*call,const ipcbus_message*message,
	const char*path,const char*name){
	ipcbus_result result={0};
	int rc=ipcbus_read_property(bus,path,name,&result);
	(void)message;
	return hw_reply(bus,call,rc,&result);
}

int hw_subject(const ipcbus_message*message,const char*unit){
	if(!message)return EINVAL;
	if(unit)return message->role==AUX_ROLE_SERVICE&&
		!strcmp(message->role_unit,unit)?0:EACCES;
	return message->role==AUX_ROLE_NONE?EACCES:0;
}
