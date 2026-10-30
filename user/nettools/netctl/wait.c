/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netctl.h"

static bool terminal(const char*state){
	return state&&(!strcmp(state,"done")||!strcmp(state,"failed")||
		!strcmp(state,"cancelled"));
}

static void ignored_event(int bus,int sub,const ipcbus_message*msg,void*data){
	(void)bus;(void)sub;(void)msg;(void)data;
}

int netctl_wait(int bus,const netctl_options*options,const char*path){
	ipcbus_result result={0};
	const char*state=NULL;
	int sub;
	uint64_t deadline=net_now_ms()+(uint64_t)options->timeout_ms;
	sub=ipcbus_subscribe(bus,path,"Events",ignored_event,NULL);
	if(sub<0&&errno!=ENOENT)return errno;
	for(;;){
		ipcbus_result_release(bus,&result);
		result=(ipcbus_result){0};
		ipcbus_read_property(bus,path,"State",&result);
		if(result.status>=0)state=ipcbus_view_string(ipcbus_view_get(
			result.value,"state"),NULL);
		if(terminal(state)){
			cJSON*value=NULL;int r=0;
			if(!net_bus_to_json(result.value,&value)){
				if(strcmp(state,"done"))r=1;
				netctl_output(options,value);
				cJSON_Delete(value);
			}else r=EIO;
			ipcbus_result_release(bus,&result);
			if(sub>=0)ipcbus_close(sub);
			return r;
		}
		if(net_now_ms()>=deadline){
			ipcbus_result_release(bus,&result);
			if(sub>=0)ipcbus_close(sub);
			return ETIMEDOUT;
		}
		{
			struct pollfd pfd={.fd=bus,.events=POLLIN};
			uint64_t left=deadline-net_now_ms();
			int wait=(int)MIN(left,(uint64_t)INT_MAX);
			if(poll(&pfd,1,wait)<0&&errno!=EINTR){
				int r=errno;
				ipcbus_result_release(bus,&result);
				if(sub>=0)ipcbus_close(sub);
				return r;
			}
			if(pfd.revents&POLLIN&&ipcbus_poll(bus,0)<0&&errno!=EINTR){
				int r=errno;
				ipcbus_result_release(bus,&result);
				if(sub>=0)ipcbus_close(sub);
				return r;
			}
		}
	}
}
