/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"widget.h"
#include<errno.h>
#include<poll.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>

uint64_t widget_now(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}

static void finish(widget_service*s,size_t i,int status,ipcbus_writer*w){
	widget_request*r=s->queue[i];
	if(!i)widget_hide(s);
	if(w)(void)ipcbus_reply_writer(r->call,0,w);
	else (void)ipcbus_reply(r->call,status,NULL);
	widget_free(r);
	memmove(&s->queue[i],&s->queue[i+1],(--s->count-i)*sizeof(r));
}

static int32_t start(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	widget_service*s=opaque;
	widget_request*r;
	int status;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(s->count==sizeof(s->queue)/sizeof(s->queue[0]))return -ENOSPC;
	{
		unsigned owned=0;
		for(size_t i=0;i<s->count;i++)
			if(s->queue[i]->uid==msg->uid)owned++;
		if(owned>=WIDGET_QUEUE_PER_UID_MAX)return -EAGAIN;
	}
	if(!(r=calloc(1,sizeof(*r))))return -ENOMEM;
	if((status=widget_read(r,s->kind,msg->value))<0)goto fail;
	for(size_t i=0;i<s->count;i++)if(msg->bus==s->queue[i]->bus&&r->id==s->queue[i]->id){
		status=-EEXIST;goto fail;
	}
	if(!(r->call=ipcbus_defer(call))){status=-errno;goto fail;}
	r->bus=msg->bus;r->uid=msg->uid;s->queue[s->count++]=r;
	return 0;
fail:
	widget_free(r);
	return status;
}

static int32_t cancel(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	widget_service*s=opaque;
	int64_t id;
	(void)bus;(void)call;
	if(ipcbus_view_count(msg->value)!=1||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"request"),&id)||id<1)return -EINVAL;
	for(size_t i=0;i<s->count;i++)if(s->queue[i]->bus==msg->bus&&s->queue[i]->id==id){
		finish(s,i,-ECANCELED,NULL);return 0;
	}
	return -ENOENT;
}

static void withdrawn(int bus,int handle,const ipcbus_message*msg,void*opaque){
	widget_service*s=opaque;
	(void)bus;(void)handle;
	for(size_t i=0;i<s->count;i++)if(ipcbus_call_id(s->queue[i]->call)==msg->call_id){
		finish(s,i,-ECANCELED,NULL);return;
	}
}

int widget_open(widget_service*s,int bus,gui_widget_kind kind,const char*path){
	int method;
	s->kind=kind;s->tick=widget_now();
	if((s->bus=bus)<0)return -1;
	if(ipcbus_set_mode(s->bus,0555)<0){
		int saved=errno;ipcbus_destroy(s->bus);s->bus=-1;errno=saved;return -1;
	}
	if((method=ipcbus_create_method_ex(s->bus,path,"Start",IPCBUS_REG_CANCEL|IPCBUS_REG_SECRET,start,s))<0||
		ipcbus_method_on_cancel(method,withdrawn)<0||
		ipcbus_create_method(s->bus,path,"Cancel",cancel,s)<0){
		int saved=errno;ipcbus_destroy(s->bus);s->bus=-1;errno=saved;return -1;
	}
	return 0;
}

void widget_close(widget_service*s){
	while(s->count)finish(s,s->count-1,-EPIPE,NULL);
	ipcbus_destroy(s->bus);s->bus=-1;
}

int widget_step(widget_service*s,int timeout){
	struct pollfd fds[2]={{.fd=s->bus,.events=POLLIN}};
	uint64_t now=widget_now();
	for(size_t i=s->count;i>0;i--)if(s->queue[i-1]->deadline<=now)finish(s,i-1,-ETIMEDOUT,NULL);
	if(s->count&&!s->window&&widget_show(s)<0){finish(s,0,-(errno?:ENODEV),NULL);return 0;}
	if(s->window){
		fds[1]=(struct pollfd){.fd=gui_window_client_poll_fd(aux_lv_window_client(s->window)),.events=POLLIN};
		if(timeout<0||timeout>16)timeout=16;
	}
	if(poll(fds,s->window?2:1,timeout)<0&&errno!=EINTR)return -1;
	if(ipcbus_poll(s->bus,0)<0&&errno!=EINTR)return -1;
	if(!s->window)return 0;
	if(aux_lv_window_poll(s->window,0)<0||!aux_lv_window_alive(s->window)){
		finish(s,0,-ECANCELED,NULL);return 0;
	}
	now=widget_now();aux_lv_tick(now-s->tick);s->tick=now;aux_lv_timer_handler();
	if(widget_now()>=s->queue[0]->deadline)finish(s,0,-ETIMEDOUT,NULL);
	else if(s->response<0)finish(s,0,s->response,NULL);
	else if(s->response){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		int status=widget_answer(s,&w,s->response);
		s->response=0;
		if(status!=-EAGAIN)finish(s,0,status,status?NULL:&w);
		ipcbus_writer_fini(&w);
	}
	if(s->window&&aux_lv_window_present(s->window)<0)finish(s,0,-EIO,NULL);
	return 0;
}
