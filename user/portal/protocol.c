/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include<errno.h>
#include<string.h>
#include<time.h>

uint64_t portal_now(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

static int text(ipcbus_view value,char*out,size_t size,bool required){
	size_t length;
	const char*str=ipcbus_view_string(value,&length);
	if(!value.at&&!required){out[0]=0;return 0;}
	if(!str||length>=size||(required&&!length)||memchr(str,0,length))return -1;
	memcpy(out,str,length);out[length]=0;
	return 0;
}

int portal_request_read(ipcbus_view value,portal_request*r){
	ipcbus_view choices,v;
	int64_t number;
	memset(r,0,sizeof(*r));
	r->timeout=60000;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		text(ipcbus_view_get(value,"kind"),r->kind,sizeof(r->kind),true)||
		text(ipcbus_view_get(value,"title"),r->title,sizeof(r->title),true)||
		text(ipcbus_view_get(value,"body"),r->body,sizeof(r->body),false)||
		text(ipcbus_view_get(value,"icon"),r->icon,sizeof(r->icon),false)||
		text(ipcbus_view_get(value,"requester"),r->requester,sizeof(r->requester),false))goto bad;
	if(strcmp(r->kind,"confirmation")&&strcmp(r->kind,"permission")&&
		strcmp(r->kind,"notification")&&strcmp(r->kind,"adb"))goto bad;
	choices=ipcbus_view_get(value,"choices");
	r->count=ipcbus_view_count(choices);
	if(ipcbus_view_type(choices)!=IPCBUS_TYPE_ARRAY||r->count<2||r->count>PORTAL_CHOICES_MAX)goto bad;
	for(unsigned i=0;i<r->count;i++)
		if(text(ipcbus_view_at(choices,i),r->choices[i],sizeof(r->choices[i]),true))goto bad;
	v=ipcbus_view_get(value,"default");
	if(v.at&&(!ipcbus_view_int(v,&number)||number!=0))goto bad;
	v=ipcbus_view_get(value,"timeout");
	if(v.at){
		if(!ipcbus_view_int(v,&number)||number<1||number>PORTAL_TIMEOUT_MAX)goto bad;
		r->timeout=number;
	}
	v=ipcbus_view_get(value,"remember");
	if(v.at&&!ipcbus_view_bool(v,&r->remember))goto bad;
	return 0;
bad:
	errno=EINVAL;return -1;
}

void portal_request_write(ipcbus_writer*w,const portal_request*r){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"kind");ipcbus_write_string(w,r->kind);
	ipcbus_write_key(w,"title");ipcbus_write_string(w,r->title);
	ipcbus_write_key(w,"body");ipcbus_write_string(w,r->body);
	ipcbus_write_key(w,"icon");ipcbus_write_string(w,r->icon);
	ipcbus_write_key(w,"requester");ipcbus_write_string(w,r->requester);
	ipcbus_write_key(w,"choices");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<r->count&&i<PORTAL_CHOICES_MAX;i++)ipcbus_write_string(w,r->choices[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"default");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"timeout");ipcbus_write_int(w,r->timeout);
	ipcbus_write_key(w,"remember");ipcbus_write_bool(w,r->remember);
	ipcbus_write_map_end(w);
}
