/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"portal.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static int string_field(ipcbus_view value,const char*name,char*out,size_t size,bool required){
	const char*text;
	size_t length;
	value=ipcbus_view_get(value,name);
	text=ipcbus_view_string(value,&length);
	if(!text&&!required){out[0]=0;return 0;}
	if(!text||!length||length>=size||memchr(text,0,length))return -EINVAL;
	memcpy(out,text,length);out[length]=0;
	return 0;
}

static int integer_field(ipcbus_view value,const char*name,int64_t*out,bool required){
	value=ipcbus_view_get(value,name);
	if(!value.at&&!required)return 0;
	if(!ipcbus_view_int(value,out))return -EINVAL;
	return 0;
}

static int token_make(char*out,size_t size,const char*kind,uint64_t id){
	int length=snprintf(out,size,"content:aux/%s-%016llx",kind,
		(unsigned long long)id);
	if(length<0||(size_t)length>=size)return -ENOSPC;
	return 0;
}

static bool document_token_valid(const char*uri){
	static const char prefix[]="content:aux/document-";
	const char*at;
	if(strncmp(uri,prefix,sizeof(prefix)-1))return false;
	at=uri+sizeof(prefix)-1;
	if(strlen(at)!=16)return false;
	for(size_t i=0;i<16;i++)if(!((at[i]>='0'&&at[i]<='9')||
		(at[i]>='a'&&at[i]<='f')||(at[i]>='A'&&at[i]<='F')))return false;
	return true;
}

static portal_uri_document*document_find(portal*s,const char*uri){
	for(size_t i=0;i<PORTAL_URI_MAX;i++)
		if(s->documents[i].used&&!strcmp(s->documents[i].uri,uri))return &s->documents[i];
	return NULL;
}

static portal_uri_grant*grant_find(portal*s,const char*uri){
	for(size_t i=0;i<PORTAL_URI_MAX;i++)
		if(s->grants[i].used&&!strcmp(s->grants[i].uri,uri))return &s->grants[i];
	return NULL;
}

static void document_clear(portal_uri_document*d){
	if(d->used&&d->fd>=0)close(d->fd);
	memset(d,0,sizeof(*d));d->fd=-1;
}

static void grant_clear(portal_uri_grant*g){
	if(g->used&&g->fd>=0)close(g->fd);
	memset(g,0,sizeof(*g));g->fd=-1;
}

static void grant_revoke(portal_uri_grant*g){
	if(g->fd>=0)close(g->fd);
	g->fd=-1;g->revoked=true;
}

static int fd_reopen(int fd){
	int copy=fcntl(fd,F_DUPFD_CLOEXEC,3);
	if(copy>=0)(void)lseek(copy,0,SEEK_SET);
	return copy;
}

static bool fd_allows(int fd,uint32_t access){
	int flags=fcntl(fd,F_GETFL);
	if(flags<0)return false;
	switch(flags&O_ACCMODE){
	case O_RDONLY:return !(access&PORTAL_URI_ACCESS_WRITE);
	case O_WRONLY:return !(access&PORTAL_URI_ACCESS_READ);
	default:return access==(PORTAL_URI_ACCESS_READ|PORTAL_URI_ACCESS_WRITE);
	}
}

static int reply_map(ipcbus_call*call,const char*uri,uint64_t expires,
	int64_t revoked,int64_t count,int fd){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(uri){ipcbus_write_key(&writer,"uri");ipcbus_write_string(&writer,uri);}
	if(expires){ipcbus_write_key(&writer,"expires");ipcbus_write_int(&writer,(int64_t)expires);}
	if(revoked>=0){ipcbus_write_key(&writer,"revoked");ipcbus_write_bool(&writer,revoked!=0);}
	if(count>=0){ipcbus_write_key(&writer,"count");ipcbus_write_int(&writer,count);}
	if(fd>=0){ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);}
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	if(fd>=0)close(fd);
	return result<0?-errno:0;
}

int portal_uri_document_add(portal*s,uint64_t owner_bus,uid_t owner_uid,
	const char*task,int fd,char*uri,size_t uri_size){
	portal_uri_document*d=NULL;
	struct stat status;
	int copy;
	if(!s||fd<0||!uri||!uri_size||!task||strlen(task)>=PORTAL_URI_TASK_MAX){errno=EINVAL;return -1;}
	if(fstat(fd,&status)<0)return -1;
	if(!S_ISREG(status.st_mode)){errno=EISDIR;return -1;}
	for(size_t i=0;i<PORTAL_URI_MAX;i++)if(!s->documents[i].used){d=&s->documents[i];break;}
	if(!d){errno=ENOSPC;return -1;}
	if((copy=fcntl(fd,F_DUPFD_CLOEXEC,3))<0)return -1;
	memset(d,0,sizeof(*d));d->fd=copy;d->used=true;
	d->id=++s->next_uri_id;
	if(!d->id||token_make(d->uri,sizeof(d->uri),"document",d->id)<0){document_clear(d);errno=ENOSPC;return -1;}
	d->owner_bus=owner_bus;d->owner_uid=owner_uid;
	strlcpy(d->task,task,sizeof(d->task));
	d->expires=portal_now()+PORTAL_URI_DEFAULT_LIFETIME;
	if(strlen(d->uri)>=uri_size){document_clear(d);errno=ENOSPC;return -1;}
	strcpy(uri,d->uri);
	return 0;
}

static int parse_access(ipcbus_view value,uint32_t*access){
	int64_t number;
	if(!ipcbus_view_int(value,&number)||number<=0||number>UINT32_MAX||
		((uint32_t)number&~(PORTAL_URI_ACCESS_READ|PORTAL_URI_ACCESS_WRITE)))return -EINVAL;
	*access=(uint32_t)number;return 0;
}

int portal_uri_grant_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_uri_document*d;
	portal_uri_grant*g=NULL;
	char document[PORTAL_URI_TOKEN_MAX],task[PORTAL_URI_TASK_MAX];
	int64_t target,lifetime=PORTAL_URI_DEFAULT_LIFETIME,request=0,target_bus;
	uint32_t access;
	int flags;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"document",document,sizeof(document),true)<0||
		string_field(msg->value,"targetTask",task,sizeof(task),true)<0||
		integer_field(msg->value,"targetUid",&target,true)<0||target<0||target>UINT32_MAX||
		integer_field(msg->value,"targetBus",&target_bus,true)<0||target_bus<=0||
		parse_access(ipcbus_view_get(msg->value,"access"),&access)<0||
		(integer_field(msg->value,"lifetime",&lifetime,false)<0) ||
		(integer_field(msg->value,"request",&request,false)<0) || request<0)
		return -EINVAL;
	if(lifetime<1||lifetime>PORTAL_URI_LIFETIME_MAX)return -EINVAL;
	if(!document_token_valid(document))return -EACCES;
	if(!(d=document_find(s,document))||d->expires<=portal_now()||
		d->owner_uid!=msg->uid||d->owner_bus!=msg->bus)return -EACCES;
	flags=fcntl(d->fd,F_GETFL);
	if(flags<0)return -errno;
	if(!fd_allows(d->fd,access))return -EACCES;
	for(size_t i=0;i<PORTAL_URI_MAX;i++)if(!s->grants[i].used||s->grants[i].revoked){
		if(s->grants[i].used)grant_clear(&s->grants[i]);
		g=&s->grants[i];break;
	}
	if(!g)return -ENOSPC;
	memset(g,0,sizeof(*g));
	g->fd=fd_reopen(d->fd);
	if(g->fd<0){g->fd=-1;return -errno;}
	g->used=true;g->id=++s->next_uri_id;g->owner_bus=d->owner_bus;
	g->target_bus=(uint64_t)target_bus;
	g->owner_uid=msg->uid;g->target_uid=(uid_t)target;g->access=access;
	strlcpy(g->task,task,sizeof(g->task));
	g->expires=portal_now()+(uint64_t)lifetime;
	if(!g->id||token_make(g->uri,sizeof(g->uri),"grant",g->id)<0){grant_clear(g);return -ENOSPC;}
	return reply_map(call,g->uri,g->expires,-1,-1,-1);
}

int portal_uri_open_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_uri_grant*g;
	char uri[PORTAL_URI_TOKEN_MAX],task[PORTAL_URI_TASK_MAX];
	uint32_t access;
	int copy;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"uri",uri,sizeof(uri),true)<0||
		string_field(msg->value,"task",task,sizeof(task),true)<0||
		parse_access(ipcbus_view_get(msg->value,"access"),&access)<0)return -EINVAL;
	if(!(g=grant_find(s,uri))||g->revoked||g->expires<=portal_now()||
		g->target_bus!=msg->bus||g->target_uid!=msg->uid||strcmp(g->task,task)||
		(access&~g->access))return -EACCES;
	copy=fd_reopen(g->fd);
	if(copy<0)return -errno;
	return reply_map(call,NULL,0,-1,-1,copy);
}

int portal_uri_revoke_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	portal_uri_grant*g;
	char uri[PORTAL_URI_TOKEN_MAX];
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"uri",uri,sizeof(uri),true)<0)return -EINVAL;
	if(!(g=grant_find(s,uri)))return -ENOENT;
	if(msg->uid&&(msg->uid!=g->owner_uid||msg->bus!=g->owner_bus))return -EACCES;
	if(!g->revoked)grant_revoke(g);
	return reply_map(call,NULL,0,1,-1,-1);
}

int portal_uri_finish_task_method(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	char task[PORTAL_URI_TASK_MAX];
	int64_t count=0;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"task",task,sizeof(task),true)<0)return -EINVAL;
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_grant*g=&s->grants[i];
		if(g->used&&!g->revoked&&(msg->uid==0||g->target_uid==msg->uid)&&
			!strcmp(g->task,task)){
			grant_revoke(g);count++;
		}
	}
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_document*d=&s->documents[i];
		if(d->used&&(msg->uid==0||d->owner_uid==msg->uid)&&!strcmp(d->task,task))
			document_clear(d);
	}
	return reply_map(call,NULL,0,-1,count,-1);
}

void portal_uri_expire(portal*s,uint64_t now){
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_grant*g=&s->grants[i];
		portal_uri_document*d=&s->documents[i];
		if(g->used&&!g->revoked&&g->expires<=now)grant_revoke(g);
		if(d->used&&d->expires<=now)document_clear(d);
	}
}

void portal_uri_close(portal*s){
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		grant_clear(&s->grants[i]);
		document_clear(&s->documents[i]);
	}
}
