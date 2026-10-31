/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Session scopes are control groups for processes a service starts for an
 * authenticated user. The service names the user and may attach the leader,
 * then waits for the group to empty, signals what is left, and removes it.
 */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<ipcbus.h>
#include<sys/stat.h>
#include"esysmgr.h"

#define ERROR_PREFIX "org.auxiliaryos.esysmgr.Error."

typedef struct session_scope{
	list node;
	uint64_t id;
	uid_t user;
	pid_t leader;
	cgroup_watch*cg;
}session_scope;

static list_queue scopes=list_queue_initiator;
static uint64_t next_scope=1;

static int32_t reply_error(ipcbus_call*call,int error,const char*message){
	const char*name=error==EINVAL?ERROR_PREFIX "InvalidArguments":
		error==EACCES||error==EPERM?ERROR_PREFIX "AccessDenied":
		error==ENOENT?ERROR_PREFIX "NoSuchScope":
		error==EBUSY?ERROR_PREFIX "Busy":ERROR_PREFIX "Failed";
	(void)ipcbus_reply_error(call,-error,name,message?message:strerror(error));
	return -error;
}

static bool from_root(ipcbus_call*call,const ipcbus_message*msg){
	if(!msg->uid)return true;
	(void)reply_error(call,EACCES,"only root may manage session scopes");
	return false;
}

static session_scope*scope_find(uint64_t id){
	for(list*l=scopes.head;l;l=list_next(l)){
		session_scope*scope=container_of(l,session_scope,node);
		if(scope->id==id)return scope;
	}
	return NULL;
}

static session_scope*request_scope(ipcbus_call*call,const ipcbus_message*msg){
	int64_t id;
	session_scope*scope;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"scope"),&id)||id<=0){
		(void)reply_error(call,EINVAL,"the request needs a session scope");
		return NULL;
	}
	if(!(scope=scope_find((uint64_t)id)))
		(void)reply_error(call,ENOENT,"no such session scope");
	return scope;
}

static int32_t write_scope(ipcbus_call*call,const session_scope*scope){
	ipcbus_writer writer;
	int32_t r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"scope");
	ipcbus_write_int(&writer,(int64_t)scope->id);
	ipcbus_write_key(&writer,"group");
	ipcbus_write_string(&writer,cgroup_path(scope->cg));
	ipcbus_write_key(&writer,"user");
	ipcbus_write_int(&writer,scope->user);
	ipcbus_write_key(&writer,"leader");
	ipcbus_write_int(&writer,scope->leader);
	ipcbus_write_map_end(&writer);
	if(writer.error)r=reply_error(call,writer.error,NULL);
	else if(ipcbus_reply_writer(call,0,&writer)<0)r=-errno;
	else r=0;
	ipcbus_writer_fini(&writer);
	return r;
}

static int32_t on_create(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	struct stat st;
	char name[64];
	int64_t user,leader;
	int error;
	(void)bus;(void)data;
	if(!from_root(call,msg))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"user"),&user)||user<0||
	   (uint64_t)user>(uid_t)-1||!ipcbus_view_int(ipcbus_view_get(msg->value,"leader"),&leader)||
	   leader<0||leader>INT32_MAX)
		return reply_error(call,EINVAL,"the request is {user: uid, leader: pid}");
	if(leader){
		snprintf(name,sizeof(name),"/proc/%d",(int)leader);
		if(stat(name,&st)<0)return reply_error(call,errno,NULL);
		if(st.st_uid!=(uid_t)user)return reply_error(call,EPERM,"the leader is not the user's");
	}
	if(!(scope=calloc(1,sizeof(*scope))))return reply_error(call,ENOMEM,NULL);
	scope->id=next_scope++;
	if(!scope->id)scope->id=next_scope++;
	scope->user=(uid_t)user;
	scope->leader=(pid_t)leader;
	snprintf(name,sizeof(name),"sessions/%llu",(unsigned long long)scope->id);
	if(!(scope->cg=cgroup_open(name,NULL,NULL))){
		error=errno?:ENOMEM;
		free(scope);
		return reply_error(call,error,"cannot make the session control group");
	}
	if(scope->leader&&(error=cgroup_join(scope->cg,scope->leader))){
		cgroup_close(scope->cg);
		free(scope);
		return reply_error(call,error,"cannot attach the session leader");
	}
	list_queue_push(&scopes,&scope->node);
	return write_scope(call,scope);
}

static int32_t on_join(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	int64_t pid=msg->tgid;
	int error;
	(void)bus;(void)data;
	if(!from_root(call,msg))return -EACCES;
	if(!(scope=request_scope(call,msg)))return 0;
	if(ipcbus_view_get(msg->value,"pid").at&&
	   (!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||pid<=0||pid>INT32_MAX))
		return reply_error(call,EINVAL,"pid is a process id");
	if((error=cgroup_join(scope->cg,(pid_t)pid)))return reply_error(call,error,NULL);
	return 0;
}

static int32_t on_signal(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	int64_t sig;
	int error;
	(void)bus;(void)data;
	if(!from_root(call,msg))return -EACCES;
	if(!(scope=request_scope(call,msg)))return 0;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"signal"),&sig)||sig<=0||sig>64)
		return reply_error(call,EINVAL,"signal is a signal number");
	if((error=cgroup_signal(scope->cg,(int)sig)))return reply_error(call,error,NULL);
	return 0;
}

static int32_t on_state(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	ipcbus_writer writer;
	pid_t pids[64];
	size_t tasks;
	int32_t r;
	(void)bus;(void)data;
	if(!from_root(call,msg))return -EACCES;
	if(!(scope=request_scope(call,msg)))return 0;
	tasks=cgroup_pids(scope->cg,pids,sizeof(pids)/sizeof(*pids));
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"populated");
	ipcbus_write_bool(&writer,cgroup_populated(scope->cg));
	ipcbus_write_key(&writer,"tasks");
	ipcbus_write_int(&writer,MIN(tasks,(size_t)INT64_MAX));
	ipcbus_write_map_end(&writer);
	if(writer.error)r=reply_error(call,writer.error,NULL);
	else if(ipcbus_reply_writer(call,0,&writer)<0)r=-errno;
	else r=0;
	ipcbus_writer_fini(&writer);
	return r;
}

static int32_t on_remove(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	int error;
	(void)bus;(void)data;
	if(!from_root(call,msg))return -EACCES;
	if(!(scope=request_scope(call,msg)))return 0;
	if(cgroup_populated(scope->cg))return reply_error(call,EBUSY,"the session scope is not empty");
	if((error=cgroup_remove(scope->cg)))return reply_error(call,error,NULL);
	list_queue_remove(&scopes,&scope->node);
	cgroup_close(scope->cg);
	free(scope);
	return 0;
}

int sessions_init(int bus){
	static const struct{const char*name;ipcbus_method_cb callback;}methods[]={
		{"CreateScope",on_create},
		{"Join",on_join},
		{"Signal",on_signal},
		{"State",on_state},
		{"Remove",on_remove},
	};
	for(size_t i=0;i<sizeof(methods)/sizeof(*methods);i++){
		if(ipcbus_create_method(bus,ESYSMGR_SESSIONS_PATH,methods[i].name,
		   methods[i].callback,NULL)<0){
			int error=errno;
			mgr_log(LOG_ERR,"cannot serve %s %s: %s",ESYSMGR_SESSIONS_PATH,
				methods[i].name,strerror(error));
			return error;
		}
	}
	return 0;
}
