/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/epoll.h>
#include<ipcbus.h>
#include"esysmgr.h"

typedef struct gate{
	char*path,*property,*value;
	int bus,sub;
	watch*watch;
}gate;

static void gate_close(gate*g){
	unwatch(g->watch);
	g->watch=NULL;
	if(g->bus>=0)ipcbus_destroy(g->bus);
	g->bus=g->sub=-1;
}

static void gate_free(unit*u){
	gate*g=u->data;
	if(!g)return;
	gate_close(g);
	free(g->path);
	free(g->property);
	free(g->value);
	free(g);
	u->data=NULL;
}

static int gate_parse(unit*u,const cfg*c,char*error,size_t len){
	gate*g=calloc(1,sizeof(*g));
	const char*path=cfg_str(cfg_get(c,"path"));
	const char*property=cfg_str(cfg_get(c,"property"));
	const char*value=cfg_str(cfg_get(c,"value"));
	if(!g)return ENOMEM;
	u->data=g;
	g->bus=g->sub=-1;
	if(!c||c->kind!=CFG_MAP||c->count!=3||!path||path[0]!='/'||!property||!*property||!value){
		snprintf(error,len,"%s: gate needs path, property and value",u->name);
		return EINVAL;
	}
	if(!(g->path=strdup(path))||!(g->property=strdup(property))||!(g->value=strdup(value)))return ENOMEM;
	return 0;
}

static void gate_value(unit*u,ipcbus_view value){
	gate*g=u->data;
	const char*s=ipcbus_view_string(value,NULL);
	if(u->status==STAT_STARTING&&s&&!strcmp(s,g->value))unit_set_active(u,STAT_STARTED);
}

static void gate_read(unit*u){
	gate*g=u->data;
	ipcbus_result res={0};
	if(ipcbus_read_property(g->bus,g->path,g->property,&res)<0)return;
	if(res.status>=0)gate_value(u,res.value);
	ipcbus_result_release(g->bus,&res);
}

static void gate_changed(int bus,int sub,const ipcbus_message*msg,void*ctx){
	unit*u=ctx;
	(void)bus;(void)sub;
	if(u->status!=STAT_STARTING)return;
	if(msg->type==IPCBUS_MSG_LOST)gate_read(u);
	else if(msg->type==IPCBUS_MSG_CHANGED||msg->type==IPCBUS_MSG_UP)gate_value(u,msg->value);
}

static void gate_ready(void*ctx,uint32_t events){
	unit*u=ctx;
	gate*g=u->data;
	(void)events;
	(void)ipcbus_poll(g->bus,0);
}

static int gate_start(unit*u){
	gate*g=u->data;
	ipcbus_result res={0};
	int r;
	gate_close(g);
	if((g->bus=ipcbus_create())<0)goto fail;
	if((g->sub=ipcbus_watch_property(g->bus,g->path,g->property,gate_changed,u))<0)goto fail;
	if(!(g->watch=watch_fd(g->bus,EPOLLIN,gate_ready,u)))goto fail;
	if(!strcmp(u->name,"kernel-boot")){
		r=ipcbus_call_method(g->bus,"/kernel/boot","CoreReady",NULL,&res);
		if(r<0)goto fail;
		r=res.status;
		ipcbus_result_release(g->bus,&res);
		if(r<0){errno=-r;goto fail;}
		mgr_log(LOG_INFO,"core ready, waiting for kernel boot");
	}
	gate_read(u);
	if(u->status==STAT_STARTING)mgr_log(LOG_INFO,"%s: waiting for %s %s=%s",u->name,g->path,g->property,g->value);
	return 0;
	fail:
	r=errno?:EIO;
	mgr_log(LOG_WARN,"%s: cannot watch %s: %s",u->name,g->path,strerror(errno));
	gate_close(g);
	return r;
}

static void gate_stop(unit*u){
	gate_close(u->data);
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

static void gate_timeout(unit*u){
	mgr_log(LOG_WARN,"%s: still waiting after %llu ms",u->name,(unsigned long long)u->timeout_start);
}

const unit_ops gate_ops={
	.parse=gate_parse,
	.start=gate_start,
	.stop=gate_stop,
	.timeout=gate_timeout,
	.free=gate_free,
};
