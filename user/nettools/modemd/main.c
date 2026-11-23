/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<unistd.h>
#include"../shared/network.h"
#include"../../hwservice/service.h"

static int32_t ping(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	(void)bus;(void)m;(void)data;
	if(!net_policy_caller(call))return -EACCES;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,getpid());
	ipcbus_write_key(&w,"ready");ipcbus_write_bool(&w,true);
	ipcbus_write_map_end(&w);
	int rc=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
	return rc;
}

static int publish(hw_service*s){
	return hw_method(s,NETD_BUS_PATH "/Modem/Control","Ping",0500,ping,NULL);
}

int modemd_main(int argc,char**argv){
	(void)argv;
	if(argc!=1){fprintf(stderr,"usage: modemd\n");return 2;}
	return hw_serve(publish);
}
