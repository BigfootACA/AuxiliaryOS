/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"portal.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static void document_clear(portal_uri_document*d);
static void grant_revoke(portal_uri_grant*g);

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

typedef struct uri_snapshot{
	ipcbus_value*value;
	uint64_t epoch,revision;
	bool done;
}uri_snapshot;

static void snapshot_reply(int bus,int handle,const ipcbus_message*msg,void*opaque){
	uri_snapshot*snapshot=opaque;
	int64_t epoch,revision;
	(void)bus;(void)handle;
	snapshot->done=true;
	if(msg->error||msg->status||msg->uid||
		integer_field(msg->value,"epoch",&epoch,true)<0||epoch<=0||
		(uint64_t)epoch!=msg->bus||
		integer_field(msg->value,"revision",&revision,true)<0||revision<0)return;
	snapshot->value=ipcbus_value_from_view(msg->value);
	snapshot->epoch=(uint64_t)epoch;
	snapshot->revision=(uint64_t)revision;
}

static const ipcbus_value*snapshot_records(int bus,const char*path,const char*key,
	size_t limit,uri_snapshot*snapshot){
	/* An authoritative snapshot must not expire because its server was scheduled late. */
	int handle=ipcbus_call_method_async(bus,path,"Snapshot",NULL,-1,snapshot_reply,snapshot);
	if(handle<0)return NULL;
	while(!snapshot->done){
		if(ipcbus_poll(bus,-1)>=0||errno==EINTR)continue;
		ipcbus_close(handle);
		return NULL;
	}
	const ipcbus_value*records=ipcbus_value_get(snapshot->value,key);
	if(ipcbus_value_type(records)!=IPCBUS_TYPE_ARRAY||ipcbus_value_count(records)>limit)return NULL;
	return records;
}

static bool value_string_eq(const ipcbus_value*item,const char*key,const char*expected){
	size_t length;
	const char*value=ipcbus_value_as_string(ipcbus_value_get(item,key),&length);
	return value&&length==strlen(expected)&&!memcmp(value,expected,length);
}

static bool identity_live(const ipcbus_value*tasks,const ipcbus_value*packages,
	uint64_t bus,uid_t uid,const char*package,const char*task){
	bool installed=!uid&&!strcmp(package,"system");
	for(size_t i=0;!installed&&i<ipcbus_value_count(packages);i++){
		const ipcbus_value*record=ipcbus_value_at(packages,i);
		int64_t runtime;
		installed=value_string_eq(record,"package",package)&&
			ipcbus_value_as_int(ipcbus_value_get(record,"uid"),&runtime)&&runtime==(int64_t)uid;
	}
	if(!installed)return false;
	for(size_t i=0;i<ipcbus_value_count(tasks);i++){
		const ipcbus_value*record=ipcbus_value_at(tasks,i);
		int64_t runtime,lease;
		if(value_string_eq(record,"task",task)&&value_string_eq(record,"package",package)&&
			ipcbus_value_as_int(ipcbus_value_get(record,"uid"),&runtime)&&runtime==(int64_t)uid&&
			ipcbus_value_as_int(ipcbus_value_get(record,"bus"),&lease)&&lease==(int64_t)bus)
			return true;
	}
	return false;
}

static bool uri_refresh(portal*s,uint64_t bus,uid_t uid,const char*package,const char*task,
	uint64_t target,uid_t target_uid,const char*target_package,const char*target_task){
	uri_snapshot ts={0},ps={0};
	const ipcbus_value*tasks=snapshot_records(s->backend,GUI_TASK_PATH,"tasks",GUI_TASK_LIMIT,&ts);
	const ipcbus_value*packages=tasks?snapshot_records(s->backend,PKGD_PACKAGES_PATH,
		"packages",PKGD_PACKAGE_LIMIT,&ps):NULL;
	bool live=false;
	if(!packages)goto done;

	/* An unseen uninstall may have been followed by a reinstall. */
	bool unseen_removal=s->package_stream.epoch&&
		(s->package_stream.epoch!=ps.epoch||s->package_stream.revision!=ps.revision);
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_document*d=&s->documents[i];
		portal_uri_grant*g=&s->grants[i];
		if(d->used&&(unseen_removal||
			!identity_live(tasks,packages,d->owner_bus,d->owner_uid,d->package,d->task)))
			document_clear(d);
		if(g->used&&!g->revoked&&(unseen_removal||
			!identity_live(tasks,packages,g->owner_bus,g->owner_uid,g->owner_package,g->owner_task)||
			!identity_live(tasks,packages,g->target_bus,g->target_uid,g->package,g->task)))
			grant_revoke(g);
	}
	s->task_stream=(portal_uri_stream){.epoch=ts.epoch,.revision=ts.revision};
	s->package_stream=(portal_uri_stream){.epoch=ps.epoch,.revision=ps.revision};
	live=identity_live(tasks,packages,bus,uid,package,task)&&
		(!target||identity_live(tasks,packages,target,target_uid,target_package,target_task));
done:
	ipcbus_value_free(ts.value);
	ipcbus_value_free(ps.value);
	return live;
}

static bool next_event(portal_uri_stream*stream,const ipcbus_message*msg){
	int64_t epoch,revision;
	if(msg->type==IPCBUS_MSG_LOST||msg->type==IPCBUS_MSG_HANGUP){
		stream->dirty=true;
		return false;
	}
	if(msg->type!=IPCBUS_MSG_EVENT||msg->uid)return false;
	if(integer_field(msg->value,"epoch",&epoch,true)<0||epoch<=0||
		(uint64_t)epoch!=msg->bus||
		integer_field(msg->value,"revision",&revision,true)<0||revision<=0)return false;
	if(stream->epoch==(uint64_t)epoch&&(uint64_t)revision<=stream->revision)return false;
	if(stream->epoch!=(uint64_t)epoch||(uint64_t)revision!=stream->revision+1){
		stream->dirty=true;
		return false;
	}
	return !stream->dirty;
}

static void revoke_package(portal*s,const char*package){
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_grant*g=&s->grants[i];
		portal_uri_document*d=&s->documents[i];
		if(g->used&&!g->revoked&&(!strcmp(g->package,package)||
			!strcmp(g->owner_package,package)))grant_revoke(g);
		if(d->used&&!strcmp(d->package,package))document_clear(d);
	}
}

static int64_t revoke_task(portal*s,const char*task){
	int64_t count=0;
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_grant*g=&s->grants[i];
		portal_uri_document*d=&s->documents[i];
		if(g->used&&!g->revoked&&(!strcmp(g->task,task)||!strcmp(g->owner_task,task))){
			grant_revoke(g);
			count++;
		}
		if(d->used&&!strcmp(d->task,task))document_clear(d);
	}
	return count;
}

void portal_uri_package_event(int bus,int handle,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	char package[PORTAL_URI_PACKAGE_MAX],kind[32];
	(void)bus;(void)handle;
	if(!next_event(&s->package_stream,msg))return;
	if(string_field(msg->value,"kind",kind,sizeof(kind),true)<0||strcmp(kind,"package-removed")||
		string_field(msg->value,"package",package,sizeof(package),true)<0)return;
	revoke_package(s,package);
	s->package_stream.revision++;
}

void portal_uri_task_event(int bus,int handle,const ipcbus_message*msg,void*opaque){
	portal*s=opaque;
	char task[PORTAL_URI_TASK_MAX],kind[32];
	(void)bus;(void)handle;
	if(!next_event(&s->task_stream,msg))return;
	if(string_field(msg->value,"kind",kind,sizeof(kind),true)<0||strcmp(kind,"task-exit")||
		string_field(msg->value,"task",task,sizeof(task),true)<0)return;
	revoke_task(s,task);
	s->task_stream.revision++;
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
	const char*package,const char*task,int fd,char*uri,size_t uri_size){
	portal_uri_document*d=NULL;
	struct stat status;
	size_t owned=0;
	int copy;
	if(!s||fd<0||!uri||!uri_size||!package||!package[0]||strlen(package)>=PORTAL_URI_PACKAGE_MAX||
		!task||strlen(task)>=PORTAL_URI_TASK_MAX){errno=EINVAL;return -1;}
	if(!uri_refresh(s,owner_bus,owner_uid,package,task,0,0,NULL,NULL)){
		errno=EACCES;return -1;
	}
	if(fstat(fd,&status)<0)return -1;
	if(!S_ISREG(status.st_mode)){errno=EISDIR;return -1;}
	portal_uri_expire(s,portal_now());
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_document*entry=&s->documents[i];
		if(entry->used){
			if(entry->owner_uid==owner_uid)owned++;
		}else if(!d)d=entry;
	}
	if(owned>=PORTAL_URI_DOCUMENTS_PER_UID){errno=EDQUOT;return -1;}
	if(!d){errno=ENOSPC;return -1;}
	if((copy=fcntl(fd,F_DUPFD_CLOEXEC,3))<0)return -1;
	memset(d,0,sizeof(*d));d->fd=copy;d->used=true;
	d->id=++s->next_uri_id;
	if(!d->id||token_make(d->uri,sizeof(d->uri),"document",d->id)<0){document_clear(d);errno=ENOSPC;return -1;}
	d->owner_bus=owner_bus;d->owner_uid=owner_uid;
	strlcpy(d->package,package,sizeof(d->package));
	strlcpy(d->task,task,sizeof(d->task));
	d->expires=portal_now()+PORTAL_URI_DEFAULT_LIFETIME;
	if(strlen(d->uri)>=uri_size){document_clear(d);errno=ENOSPC;return -1;}
	strcpy(uri,d->uri);
	return 0;
}

void portal_uri_document_discard(portal*s,const char*uri){
	portal_uri_document*d=document_find(s,uri);
	if(d)document_clear(d);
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
	char document[PORTAL_URI_TOKEN_MAX],package[PORTAL_URI_PACKAGE_MAX],task[PORTAL_URI_TASK_MAX];
	int64_t target,lifetime=PORTAL_URI_DEFAULT_LIFETIME,request=0,target_bus;
	uint32_t access;
	int flags;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"document",document,sizeof(document),true)<0||
		string_field(msg->value,"targetPackage",package,sizeof(package),true)<0||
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
	if(!uri_refresh(s,d->owner_bus,d->owner_uid,d->package,d->task,
		(uint64_t)target_bus,(uid_t)target,package,task)||!d->used)return -EACCES;
	flags=fcntl(d->fd,F_GETFL);
	if(flags<0)return -errno;
	if(!fd_allows(d->fd,access))return -EACCES;
	portal_uri_expire(s,portal_now());
	if(!d->used)return -EACCES;
	size_t owned=0;
	for(size_t i=0;i<PORTAL_URI_MAX;i++){
		portal_uri_grant*entry=&s->grants[i];
		if(entry->used&&!entry->revoked){
			if(entry->owner_uid==d->owner_uid)owned++;
		}else if(!g)g=entry;
	}
	if(owned>=PORTAL_URI_GRANTS_PER_UID)return -EDQUOT;
	if(!g)return -ENOSPC;
	grant_clear(g);
	g->fd=fd_reopen(d->fd);
	if(g->fd<0){g->fd=-1;return -errno;}
	g->used=true;g->id=++s->next_uri_id;g->owner_bus=d->owner_bus;
	g->target_bus=(uint64_t)target_bus;
	g->owner_uid=msg->uid;g->target_uid=(uid_t)target;g->access=access;
	strlcpy(g->package,package,sizeof(g->package));
	strlcpy(g->task,task,sizeof(g->task));
	strlcpy(g->owner_package,d->package,sizeof(g->owner_package));
	strlcpy(g->owner_task,d->task,sizeof(g->owner_task));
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
	if(!uri_refresh(s,g->owner_bus,g->owner_uid,g->owner_package,g->owner_task,
		g->target_bus,g->target_uid,g->package,g->task)||g->revoked)return -EACCES;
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
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	if(ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		string_field(msg->value,"task",task,sizeof(task),true)<0)return -EINVAL;
	if(msg->uid)return -EACCES;
	ipcbus_value*id=ipcbus_value_string(task);
	if(!id)return -ENOMEM;
	ipcbus_result reply={.timeout_ms=500};
	int error=ipcbus_call_method(s->backend,GUI_TASK_PATH,"Finish",id,&reply)<0?-errno:reply.status;
	ipcbus_result_release(s->backend,&reply);
	ipcbus_value_free(id);
	if(error&&error!=-ENOENT)return error;
	return reply_map(call,NULL,0,-1,revoke_task(s,task),-1);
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
	s->package_stream=(portal_uri_stream){0};
	s->task_stream=(portal_uri_stream){0};
}
