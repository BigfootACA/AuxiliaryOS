/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include"../notification/protocol.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define PORTAL_NOTICES_PENDING 8
#define PORTAL_NOTICES_ONCE 32
#define PORTAL_NOTICE_ONCE_MAX 64

typedef struct portal_notices{
	notification_message pending[PORTAL_NOTICES_PENDING];
	size_t count;
	char shown[PORTAL_NOTICES_ONCE][PORTAL_NOTICE_ONCE_MAX+1];
	size_t shown_count;
}portal_notices;

static bool notice_text(ipcbus_view value,const char*key,char*out,size_t size,bool required){
	size_t length=0;
	const char*text=ipcbus_view_string(ipcbus_view_get(value,key),&length);
	if(!text)return !required;
	if(length>=size||memchr(text,0,length))return false;
	memcpy(out,text,length);
	out[length]=0;
	return true;
}

/* A system service's notice, forwarded to the desktop's notification service. */
int32_t portal_notify(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_notices*n=s->notices;
	notification_message*message;
	char once[PORTAL_NOTICE_ONCE_MAX+1]={0};
	(void)bus;
	(void)call;
	if(msg->uid)return -EACCES;
	if(!notice_text(msg->value,"once",once,sizeof(once),false))return -EINVAL;
	if(!n){
		if(!(n=calloc(1,sizeof(*n))))return -ENOMEM;
		s->notices=n;
	}
	for(size_t i=0;once[0]&&i<n->shown_count;i++)
		if(!strcmp(n->shown[i],once))return 0;
	if(n->count==PORTAL_NOTICES_PENDING)return -EBUSY;
	if(once[0]&&n->shown_count==PORTAL_NOTICES_ONCE)return -ENOSPC;
	message=&n->pending[n->count];
	notification_message_init(message);
	if(!notice_text(msg->value,"title",message->title,sizeof(message->title),true)||
		!notice_text(msg->value,"body",message->body,sizeof(message->body),true)||
		!notice_text(msg->value,"app",message->app,sizeof(message->app),false)||
		!notice_text(msg->value,"icon",message->icon,sizeof(message->icon),false))
		return -EINVAL;
	if(notification_message_validate(message)<0)return -errno;
	if(once[0])
		strcpy(n->shown[n->shown_count++],once);
	n->count++;
	s->adb_dirty=true;
	return 0;
}

/* Notices stay queued until the notification service takes them. */
void portal_notify_flush(portal*s){
	portal_notices*n=s->notices;
	size_t sent=0;
	if(!n)return;
	while(sent<n->count){
		if(notification_client_submit(s->backend,NOTIFICATION_BUS_PATH,
			&n->pending[sent],NULL)<0)break;
		sent++;
	}
	if(!sent)return;
	memmove(n->pending,n->pending+sent,(n->count-sent)*sizeof(*n->pending));
	n->count-=sent;
}
