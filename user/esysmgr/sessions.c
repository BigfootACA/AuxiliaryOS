/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Session scopes are control groups for processes a service starts for an
 * authenticated user. A scope belongs to the active service cgroup that made
 * it and to its owner process, which names the user and may attach the leader.
 * The service then waits for the group to empty, signals what is left, and
 * removes it. Scopes left by a dead owner are killed and reaped.
 */
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<ipcbus.h>
#include<sys/capability.h>
#include<sys/epoll.h>
#include<sys/prctl.h>
#include<syscall.h>
#include"esysmgr.h"

#define ERROR_PREFIX "org.auxiliaryos.esysmgr.Error."
#define SCOPE_CGROUP_MAX 512
#define SCOPES_PER_OWNER ESYSMGR_SCOPES_PER_OWNER
#define SCOPES_PER_SERVICE ESYSMGR_SCOPES_PER_SERVICE
#define SCOPES_TOTAL 1024
#define SCOPE_CLOSE_MAX_MS 10000U
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

typedef struct session_scope{
	list node;
	uint64_t id;
	uid_t user;
	pid_t leader;
	pid_t owner;
	int leader_pidfd;
	int owner_pidfd;
	watch*owner_watch;
	char service[SCOPE_CGROUP_MAX];
	cgroup_watch*cg;
	bool closing,admin,app;
	uint64_t close_deadline_ms;
}session_scope;

static list_queue scopes=list_queue_initiator;
static uint64_t next_scope=1;
static size_t scope_count;
static int changed=-1;
static mgr_timer scope_cleanup_timer;

static void scope_close(session_scope*scope);
static bool scope_task_gone(int pidfd);
static void scope_arm_cleanup_timer(void);

static void scope_check_all(void){
	char service[SCOPE_CGROUP_MAX];
	for(list*l=scopes.head;l;){
		list*next=list_next(l);
		session_scope*scope=container_of(l,session_scope,node);
		if(scope->closing){
			if(!cgroup_populated(scope->cg))scope_close(scope);
		}
		else if(scope_task_gone(scope->owner_pidfd)||
			(!scope->admin&&(service_cgroup_of_pid(scope->owner,service,sizeof(service))||
			strcmp(service,scope->service))))scope_close(scope);
		l=next;
	}
}

static void scope_cgroup_event(int bus,int sub,const ipcbus_message*message,void*data){
	(void)bus;(void)sub;(void)message;(void)data;
	scope_check_all();
}

static void scope_cleanup_fire(mgr_timer*timer){
	uint64_t now=now_ms();
	(void)timer;
	for(list*l=scopes.head,*next;l;l=next){
		session_scope*scope;
		next=list_next(l);
		scope=container_of(l,session_scope,node);
		if(scope->closing&&scope->close_deadline_ms<=now)scope_close(scope);
	}
	scope_arm_cleanup_timer();
}

static void owner_gone(void*data,uint32_t events){
	session_scope*scope=data;
	(void)events;
	unwatch(scope->owner_watch);
	scope->owner_watch=NULL;
	scope_close(scope);
}

static void scope_changed(void*data){
	session_scope*scope=data;
	ipcbus_writer writer;
	bool populated;
	if(scope->closing){
		if(!cgroup_populated(scope->cg))scope_close(scope);
		return;
	}
	populated=cgroup_populated(scope->cg);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"scope");
	ipcbus_write_int(&writer,(int64_t)scope->id);
	ipcbus_write_key(&writer,"populated");
	ipcbus_write_bool(&writer,populated);
	ipcbus_write_map_end(&writer);
	if(ipcbus_send_channel_writer(changed,&writer)<0)
		mgr_log(LOG_WARN,"cannot announce session state: %s",strerror(errno));
	ipcbus_writer_fini(&writer);
}

static int32_t reply_error(ipcbus_call*call,int error,const char*message){
	const char*name=error==EINVAL?ERROR_PREFIX "InvalidArguments":
		error==EACCES||error==EPERM?ERROR_PREFIX "AccessDenied":
		error==ENOENT?ERROR_PREFIX "NoSuchScope":
		error==EBUSY?ERROR_PREFIX "Busy":
		error==ENOSPC?ERROR_PREFIX "ResourceExhausted":ERROR_PREFIX "Failed";
	(void)ipcbus_reply_error(call,-error,name,message?message:strerror(error));
	return -error;
}

/* Full root admin as the kernel stamped the call: real and effective uid 0, every capability and the admin role. */
static bool caller_admin(const ipcbus_message*msg){
	return (msg->flags&IPCBUS_MSGF_ADMIN)!=0;
}

static bool caller_service(ipcbus_call*call,const ipcbus_message*msg,
	char*service,size_t len){
	int error;
	/* An admin is no service: it keeps no service name, and acts on every scope. */
	if(caller_admin(msg)){
		service[0]=0;
		return true;
	}
	error=service_cgroup_of_pid(msg->tgid,service,len);
	if(!error){
		if(service_session_scopes(service))return true;
		(void)reply_error(call,EACCES,"this service may not make session scopes");
		return false;
	}
	(void)reply_error(call,EACCES,"only a system service may manage session scopes");
	return false;
}

static session_scope*scope_find(uint64_t id){
	for(list*l=scopes.head;l;l=list_next(l)){
		session_scope*scope=container_of(l,session_scope,node);
		if(scope->id==id)return scope;
	}
	return NULL;
}

static size_t service_scopes(const char*service){
	size_t count=0;
	for(list*l=scopes.head;l;l=list_next(l)){
		session_scope*scope=container_of(l,session_scope,node);
		if(!strcmp(scope->service,service))count++;
	}
	return count;
}

static size_t owner_scopes(pid_t owner){
	size_t count=0;
	for(list*l=scopes.head;l;l=list_next(l)){
		session_scope*scope=container_of(l,session_scope,node);
		if(scope->owner==owner)count++;
	}
	return count;
}

static int scope_pidfd(pid_t pid){
	return (int)syscall(SYS_pidfd_open,(long)pid,0);
}

/* /proc/<pid> reports root here, so the task's own status names its user and parent. */
static int scope_task_field(pid_t pid,const char*field,unsigned long*value){
	char path[64],text[512],*line,*end;
	size_t length=strlen(field);
	ssize_t n;
	int fd;
	if(snprintf(path,sizeof(path),"/proc/%d/status",(int)pid)>=(int)sizeof(path))return ERANGE;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return errno;
	n=read(fd,text,sizeof(text)-1);
	close(fd);
	if(n<0)return errno;
	text[n]=0;
	for(line=text;line&&(strncmp(line,field,length)||line[length]!=':');)
		if((line=strchr(line,'\n')))line++;
	if(!line)return EPROTO;
	for(line+=length+1;*line==' '||*line=='\t';line++);
	if(*line<'0'||*line>'9')return EPROTO;
	*value=strtoul(line,&end,10);
	return end==line?EPROTO:0;
}

/* The scope of an application takes only what the process that made it started. */
static int scope_task_child(const session_scope*scope,pid_t pid){
	unsigned long parent;
	int error=scope_task_field(pid,"PPid",&parent);
	if(error)return error;
	return parent==(unsigned long)scope->owner?0:EACCES;
}

static bool scope_task_gone(int pidfd){
	struct pollfd ready={.fd=pidfd,.events=POLLIN};
	return pidfd<0||(poll(&ready,1,0)>0&&(ready.revents&(POLLIN|POLLHUP)));
}

uint64_t sessions_new_id(void){
	uint64_t first=next_scope;
	for(;;){
		uint64_t id=next_scope++;
		if(!next_scope)next_scope=1;
		if(!scope_find(id))return id;
		if(next_scope==first)return 0;
	}
}

static void scope_drop(session_scope*scope){
	list_queue_remove(&scopes,&scope->node);
	cgroup_close(scope->cg);
	unwatch(scope->owner_watch);
	if(scope->leader_pidfd>=0)close(scope->leader_pidfd);
	if(scope->owner_pidfd>=0)close(scope->owner_pidfd);
	free(scope);
	scope_count--;
	scope_arm_cleanup_timer();
}

static void scope_arm_cleanup_timer(void){
	uint64_t due=0;
	for(list*l=scopes.head;l;l=list_next(l)){
		session_scope*scope=container_of(l,session_scope,node);
		uint64_t deadline=scope->closing?scope->close_deadline_ms:0;
		if(deadline&&(!due||deadline<due))due=deadline;
	}
	if(due){
		scope_cleanup_timer.fn=scope_cleanup_fire;
		timer_arm(&scope_cleanup_timer,due);
	}else timer_cancel(&scope_cleanup_timer);
}

// Kill what is left and remove the scope once its group is empty.
static void scope_close(session_scope*scope){
	int error;
	uint64_t now;
	if(!scope)return;
	now=now_ms();
	if(!scope->closing){
		scope->closing=true;
		scope->close_deadline_ms=now+SCOPE_CLOSE_MAX_MS;
	}
	if(now>=scope->close_deadline_ms){
		mgr_log(LOG_ERR,"session %llu: giving up cgroup cleanup after %u ms",
			(unsigned long long)scope->id,SCOPE_CLOSE_MAX_MS);
		scope_drop(scope);
		return;
	}
	if(cgroup_populated(scope->cg)){
		(void)cgroup_kill_all(scope->cg);
		if(cgroup_populated(scope->cg)){
			scope_arm_cleanup_timer();
			return;
		}
	}
	if((error=cgroup_remove_empty_children(scope->cg))&&error!=ENOENT){
		mgr_log(LOG_WARN,"session %llu: cannot remove empty child groups: %s",
			(unsigned long long)scope->id,strerror(error));
		scope_arm_cleanup_timer();
		return;
	}
	if((error=cgroup_remove(scope->cg))&&error!=ENOENT){
		mgr_log(LOG_WARN,"session %llu: cannot remove its control group: %s",
			(unsigned long long)scope->id,strerror(error));
		scope_arm_cleanup_timer();
		return;
	}
	scope_drop(scope);
}

static session_scope*request_scope(ipcbus_call*call,const ipcbus_message*msg,
	const char*service){
	int64_t id;
	session_scope*scope;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"scope"),&id)||id<=0){
		(void)reply_error(call,EINVAL,"the request needs a session scope");
		return NULL;
	}
	if(!(scope=scope_find((uint64_t)id)))
		(void)reply_error(call,ENOENT,"no such session scope");
	else if(!caller_admin(msg)&&strcmp(scope->service,service)){
		(void)reply_error(call,EACCES,"the scope belongs to another service");
		scope=NULL;
	}else if(scope->closing){
		(void)reply_error(call,EBUSY,"the session scope is closing");
		scope=NULL;
	}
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
	char name[64],service[SCOPE_CGROUP_MAX],leader_service[SCOPE_CGROUP_MAX];
	const char*display=NULL;
	ipcbus_view place=ipcbus_view_get(msg->value,"display");
	unsigned long leader_uid=0;
	int64_t user,leader;
	int error,r,owner_pidfd,leader_pidfd=-1;
	(void)bus;(void)data;
	if(!caller_service(call,msg,service,sizeof(service)))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"user"),&user)||user<0||
	   (uint64_t)user>(uid_t)-1||!ipcbus_view_int(ipcbus_view_get(msg->value,"leader"),&leader)||
	   leader<0||leader>INT32_MAX)
		return reply_error(call,EINVAL,"the request is {user: uid, leader: pid}");
	/* An application of the desktop goes where its windows are allowed. */
	if(place.at){
		if(msg->uid||strcmp(service,ESYSMGR_CGROUP "/desktop-session"))
			return reply_error(call,EACCES,"only the desktop session places applications");
		if(!(display=ipcbus_view_string(place,NULL))||!delegated_display_identifier(display))
			return reply_error(call,EINVAL,"display is the number of an output");
	}
	if((owner_pidfd=scope_pidfd(msg->tgid))<0)
		return reply_error(call,errno?errno:ESRCH,"cannot pin the scope owner");
	if(leader){
		/* The pidfd pins the task the status and the cgroup are read for. */
		if((leader_pidfd=scope_pidfd((pid_t)leader))<0||scope_task_gone(leader_pidfd)){
			error=leader_pidfd<0?errno:ESRCH;
			close(owner_pidfd);
			if(leader_pidfd>=0)close(leader_pidfd);
			return reply_error(call,error,"the leader is not running");
		}
		if((error=scope_task_field((pid_t)leader,"Uid",&leader_uid))){
			close(owner_pidfd);
			close(leader_pidfd);
			return reply_error(call,error,NULL);
		}
		if(scope_task_gone(leader_pidfd)){
			close(owner_pidfd);
			close(leader_pidfd);
			return reply_error(call,ESRCH,"the leader is not running");
		}
		if((uid_t)leader_uid!=(uid_t)user){
			close(owner_pidfd);
			close(leader_pidfd);
			return reply_error(call,EPERM,"the leader is not the user's");
		}
		if(!caller_admin(msg)&&(service_cgroup_of_pid((pid_t)leader,leader_service,sizeof(leader_service))||
		   strcmp(leader_service,service))){
			close(owner_pidfd);
			close(leader_pidfd);
			return reply_error(call,EACCES,"the leader belongs to another service");
		}
	}
	if(owner_scopes(msg->tgid)>=SCOPES_PER_OWNER||
	   service_scopes(service)>=SCOPES_PER_SERVICE||scope_count>=SCOPES_TOTAL){
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,ENOSPC,"too many live session scopes");
	}
	if(!(scope=calloc(1,sizeof(*scope)))){
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,ENOMEM,NULL);
	}
	if(!(scope->id=sessions_new_id())){
		free(scope);
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,EAGAIN,"no session scope id is free");
	}
	scope->user=(uid_t)user;
	scope->admin=caller_admin(msg);
	scope->leader=(pid_t)leader;
	scope->owner=msg->tgid;
	scope->app=display!=NULL;
	scope->owner_pidfd=owner_pidfd;
	scope->leader_pidfd=leader_pidfd;
	snprintf(scope->service,sizeof(scope->service),"%s",service);
	if(display)snprintf(name,sizeof(name),"desktop-session/%s/apps/%llu",display,(unsigned long long)scope->id);
	else snprintf(name,sizeof(name),"sessions/%llu",(unsigned long long)scope->id);
	if(!(scope->cg=cgroup_open(name,&error,scope_changed,scope))){
		if(!error)error=ENOMEM;
		free(scope);
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,error,"cannot make the session control group");
	}
	scope->owner_watch=watch_fd(
		scope->owner_pidfd,EPOLLIN|EPOLLHUP|EPOLLERR,owner_gone,scope
	);
	if(!scope->owner_watch){
		cgroup_close(scope->cg);
		free(scope);
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,ENOMEM,"cannot watch the scope owner");
	}
	if(scope->leader&&((scope->app&&(error=scope_task_child(scope,scope->leader)))||
		(error=cgroup_join(scope->cg,scope->leader)))){
		unwatch(scope->owner_watch);
		cgroup_close(scope->cg);
		free(scope);
		close(owner_pidfd);
		if(leader_pidfd>=0)close(leader_pidfd);
		return reply_error(call,error,"cannot attach the session leader");
	}
	list_queue_push(&scopes,&scope->node);
	scope_count++;
	scope_arm_cleanup_timer();
	r=write_scope(call,scope);
	if(r<0)scope_close(scope);
	else if(scope->leader)scope_changed(scope);
	return r;
}

static int32_t on_join(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	char service[SCOPE_CGROUP_MAX],target_service[SCOPE_CGROUP_MAX];
	int64_t pid=msg->tgid;
	int error;
	(void)bus;(void)data;
	if(!caller_service(call,msg,service,sizeof(service)))return -EACCES;
	if(!(scope=request_scope(call,msg,service)))return 0;
	if(ipcbus_view_get(msg->value,"pid").at&&
	   (!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||pid<=0||pid>INT32_MAX))
		return reply_error(call,EINVAL,"pid is a process id");
	if(!caller_admin(msg)&&(service_cgroup_of_pid((pid_t)pid,target_service,sizeof(target_service))||
	   strcmp(target_service,service)))
		return reply_error(call,EACCES,"the process belongs to another service");
	if(scope->app&&(error=scope_task_child(scope,(pid_t)pid)))
		return reply_error(call,error,"the process is not a child of the scope's owner");
	if((error=cgroup_join(scope->cg,(pid_t)pid)))return reply_error(call,error,NULL);
	scope_changed(scope);
	return 0;
}

static int32_t on_signal(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	char service[SCOPE_CGROUP_MAX];
	int64_t sig;
	int error;
	(void)bus;(void)data;
	if(!caller_service(call,msg,service,sizeof(service)))return -EACCES;
	if(!(scope=request_scope(call,msg,service)))return 0;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"signal"),&sig)||sig<=0||sig>64)
		return reply_error(call,EINVAL,"signal is a signal number");
	/* SIGKILL is the guarded kill: a process forked while it goes round, or after, dies with the rest. */
	if((error=sig==SIGKILL?cgroup_kill_all(scope->cg):cgroup_signal(scope->cg,(int)sig)))return reply_error(call,error,NULL);
	return 0;
}

static int32_t on_state(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	session_scope*scope;
	ipcbus_writer writer;
	pid_t pids[64];
	char service[SCOPE_CGROUP_MAX];
	size_t tasks;
	int32_t r;
	(void)bus;(void)data;
	if(!caller_service(call,msg,service,sizeof(service)))return -EACCES;
	if(!(scope=request_scope(call,msg,service)))return 0;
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
	char service[SCOPE_CGROUP_MAX];
	int error;
	(void)bus;(void)data;
	if(!caller_service(call,msg,service,sizeof(service)))return -EACCES;
	if(!(scope=request_scope(call,msg,service)))return 0;
	if(cgroup_populated(scope->cg))return reply_error(call,EBUSY,"the session scope is not empty");
	if((error=cgroup_remove(scope->cg))&&error!=ENOENT)return reply_error(call,error,NULL);
	scope_drop(scope);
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
	if(ipcbus_subscribe(bus,"/kernel/cgroup","Events",scope_cgroup_event,NULL)<0||
	   (changed=ipcbus_create_channel(bus,ESYSMGR_SESSIONS_PATH,"Changed"))<0||
	   ipcbus_chmod(changed,0400)<0)return errno;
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
