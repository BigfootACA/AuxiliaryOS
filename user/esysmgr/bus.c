/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The control interface, on IPCBUS at ESYSMGR_BUS_PATH
 *
 *   List                       anyone: [{name, type, status, result,
 *                              description, wanted}, ...]
 *   Get {name}                 anyone: {name, type, status, result, reason,
 *                              description, source, since (ms ago), wanted,
 *                              restarting, deps: {after, wants, requires,
 *                              conflicts, before, wanted-by, required-by},
 *                              and what the unit's type describes}
 *   Start, Stop, Restart,
 *   Reload {name}              root: answered once the job is queued
 *   Enable, Disable {name}     root: links it as its install: says, and loads
 *   DaemonReload               root: reads the unit files again
 *   Shutdown {action}          root: poweroff, reboot or halt
 *   WatchClient {path, member, ownerEpoch}
 *                              root: watch one client's lifetime method
 *   WatchLeaseClient {path, member, ownerEpoch}
 *                              anyone: watch this call's lease lifetime
 *   AcquireLease {path}        a watched client: wait for a service lease
 *   ReleaseLease {path, lease} release one lease owned by the caller
 *   ReleaseLeases {}           release every lease owned by the caller
 *   UnitChanged                a channel: {name, status, result} on every change
 *   ClientDeath                a channel: {bus} when that client is gone
 *
 * Every answer's status is 0 or a negative errno; a failure is an error
 * answer named org.auxiliaryos.esysmgr.Error.*, with a message for people.
 * The kernel keeps the root methods from anyone else, and they check the
 * caller once more themselves.
 *
 * A service with bus-activate is the activator of each prefix it names: a
 * call nobody serves under one starts it, and the callers wait for it, until
 * the method is there. One that fails to start, or goes down without
 * serving it, has them fail at once instead of waiting it out; one that
 * ended well without serving it is started again for them, a time or two.
 */
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/stat.h>
#include<ipcbus.h>
#include"esysmgr.h"

#define ERROR_PREFIX "org.auxiliaryos.esysmgr.Error."

// a prefix a service is started for
typedef struct activator{
	list node;
	char*unit;
	char*prefix;
	int handle;
}activator;

/*
 * A method callers wait for a unit to serve, its activator asked to start
 * it: kept until the method is there, which watch tells, rather than until
 * the unit is up, which says nothing of whether it will serve it. The
 * kernel asks only once for callers that come while one is waiting, so
 * one dropped early would leave them all waiting to their timeouts.
 */
typedef struct activation{
	list node;
	int handle;
	int watch;
	char*unit;
	char*path;
	char*name;
	// the unit started again for it, having ended well without serving it
	unsigned again;
	// its unit went down meanwhile: settled from the loop, see activations_settle_soon
	bool settle_due;
	// when the kernel last asked for it; see activations_expire
	uint64_t asked_ms;
}activation;

// how many times a unit that ended well without serving what it was started for is started again for it
#define ACTIVATION_AGAIN_MAX 2
#define CLIENT_LINK_MAX 16
#define CLIENT_LINK_UID_MAX 2
#define CLIENT_LINK_UNPRIV_MAX 12
#define CLIENT_LINK_IDLE_MS 10000

static int bus=-1;
static int changed=-1;
static int client_deaths=-1;
static mgr_timer block_event_retry={.fn=NULL};
static int delegated_changed=-1;
static list_queue activators=list_queue_initiator;
static list_queue activations=list_queue_initiator;

/* One link per authenticated client bus, its cleanup run exactly once. */
typedef struct client_link{
	list node;
	uint64_t bus;
	uid_t uid;
	int watch;
	mgr_timer timer;
}client_link;

static list_queue client_links=list_queue_initiator;
static size_t client_link_count;
static void client_gone(void*userdata);

static void block_event_retry_fire(mgr_timer*t){
	(void)t;
	unit_dispatch();
}

static void on_block_event(int handle,int sub,const ipcbus_message*message,void*opaque){
	const char*action,*subsystem;
	(void)handle;(void)sub;(void)opaque;
	if(message->type==IPCBUS_MSG_LOST){
		timer_arm_in(&block_event_retry,100);
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	action=ipcbus_view_string(ipcbus_view_get(message->value,"ACTION"),NULL);
	subsystem=ipcbus_view_string(ipcbus_view_get(message->value,"SUBSYSTEM"),NULL);
	if(!action||!subsystem||strcmp(subsystem,"block")||
		(strcmp(action,"add")&&strcmp(action,"change")))return;
	/* Let block-links publish the matching by-name symlink before dispatch. */
	timer_arm_in(&block_event_retry,100);
}

static client_link*find_client_link(uint64_t owner){
	for(list*l=client_links.head;l;l=list_next(l)){
		client_link*link=container_of(l,client_link,node);
		if(link->bus==owner)return link;
	}
	return NULL;
}

static void client_link_expire(mgr_timer*timer){
	client_link*link=timer->ctx;
	if(find_client_link(link->bus)==link)
		bus_client_unlink(link->bus);
}

static void remove_client_link(client_link*link){
	timer_cancel(&link->timer);
	list_queue_remove(&client_links,&link->node);
	client_link_count--;
}

bool bus_client_watched(uint64_t owner){return find_client_link(owner)!=NULL;}

void bus_client_hold(uint64_t owner){
	client_link*link=find_client_link(owner);
	if(link)timer_cancel(&link->timer);
}

/* A normal stop releases the link: the client may bind a fresh one later. */
void bus_client_unlink(uint64_t owner){
	client_link*link=find_client_link(owner);
	if(!link)return;
	if(lease_owner_has(owner)||service_client_bound(owner)){
		timer_cancel(&link->timer);
		return;
	}
	remove_client_link(link);
	if(link->watch>=0)ipcbus_unlink_to_death(link->watch);
	free(link);
}

void bus_test_client_gone(uint64_t owner){
	client_link*link=find_client_link(owner);
	if(link)client_gone(link);
}

/*
 * A watched registration bus is gone: exactly one cleanup, then the link
 * is closed so a later owner of the same name cannot fire it again. The
 * event goes before the units are stopped, while their states still change.
 */
static void client_gone(void*userdata){
	client_link*link=userdata;
	uint64_t owner=link->bus;
	ipcbus_writer w;
	remove_client_link(link);
	if(link->watch>=0)ipcbus_unlink_to_death(link->watch);
	if(client_deaths>=0){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"bus");
		ipcbus_write_int(&w,(int64_t)owner);
		ipcbus_write_map_end(&w);
		if(!w.error)(void)ipcbus_send_channel_writer(client_deaths,&w);
		ipcbus_writer_fini(&w);
	}
	service_client_died(owner);
	lease_client_died(owner);
	free(link);
}

/* ---------------------------------------------------------------- answers */

// what an error is called
static const char*error_name(int e){
	switch(e){
		case ENOENT:return ERROR_PREFIX "NoSuchUnit";
		case EINVAL:return ERROR_PREFIX "InvalidArguments";
		case EACCES:
		case EPERM:return ERROR_PREFIX "AccessDenied";
		case ENOTSUP:return ERROR_PREFIX "NotSupported";
		case EAGAIN:return ERROR_PREFIX "NotActive";
		case EBUSY:return ERROR_PREFIX "Busy";
		case ESHUTDOWN:return ERROR_PREFIX "ShuttingDown";
		case ENOMEM:return ERROR_PREFIX "NoMemory";
		case ENOSPC:return ERROR_PREFIX "ResourceExhausted";
		default:return ERROR_PREFIX "Failed";
	}
}

static int32_t reply_error_as(ipcbus_call*call,int e,const char*name,const char*message){
	ipcbus_reply_error(call,-e,name,message&&*message?message:strerror(e));
	return -e;
}

static int32_t reply_error(ipcbus_call*call,int e,const char*message){
	return reply_error_as(call,e,error_name(e),message);
}

static int32_t reply_writer(ipcbus_call*call,ipcbus_writer*w){
	int32_t r;
	// what could not be written cannot be sent either
	if(w->error)r=reply_error(call,w->error,NULL);
	else if(ipcbus_reply_writer(call,0,w)<0)r=-errno;
	else r=0;
	ipcbus_writer_fini(w);
	return r;
}

static void write_string(ipcbus_writer*w,const char*key,const char*value){
	ipcbus_write_key(w,key);
	if(value)ipcbus_write_string(w,value);
	else ipcbus_write_null(w);
}

// the unit the request {name} names; NULL with the answer given when there is none
static unit*request_unit(ipcbus_call*call,const ipcbus_message*msg,const char**name){
	unit*u;
	char text[300];
	*name=ipcbus_view_string(ipcbus_view_get(msg->value,"name"),NULL);
	if(!*name){
		reply_error(call,EINVAL,"the request is {name: a unit}");
		return NULL;
	}
	if(!(u=unit_find(*name))){
		snprintf(text,sizeof(text),"no unit %s",*name);
		reply_error(call,ENOENT,text);
	}
	return u;
}

// root's methods answer anyone else no, whatever permissions the kernel was given
static bool from_root(ipcbus_call*call,const ipcbus_message*msg){
	if(!msg->uid)return true;
	reply_error(call,EACCES,"only root may do that");
	return false;
}

/* ------------------------------------------------------- anyone's methods */

static int32_t on_list(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_writer w;
	(void)b;(void)msg;(void)ud;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		ipcbus_write_map_begin(&w);
		write_string(&w,"name",u->name);
		write_string(&w,"type",unit_type_name(u->type));
		write_string(&w,"status",unit_status_name(u->status));
		write_string(&w,"result",unit_result_name(u->result));
		write_string(&w,"description",u->description);
		ipcbus_write_key(&w,"wanted");
		ipcbus_write_bool(&w,u->wanted);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	return reply_writer(call,&w);
}

static void write_deps(ipcbus_writer*w,unit*u,const char*key,dep_kind kind,bool reverse){
	size_t n=unit_deps(u,kind,reverse,NULL,0);
	unit**others=n?calloc(n,sizeof(*others)):NULL;
	ipcbus_write_key(w,key);
	ipcbus_write_array_begin(w);
	if(others){
		n=unit_deps(u,kind,reverse,others,n);
		for(size_t i=0;i<n;i++)ipcbus_write_string(w,others[i]->name);
		free(others);
	}
	ipcbus_write_array_end(w);
}

static int32_t on_get(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	ipcbus_writer w;
	const char*name;
	uint64_t now=now_ms();
	unit*u;
	(void)b;(void)ud;
	if(!(u=request_unit(call,msg,&name)))return 0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_string(&w,"name",u->name);
	write_string(&w,"type",unit_type_name(u->type));
	write_string(&w,"status",unit_status_name(u->status));
	write_string(&w,"result",unit_result_name(u->result));
	write_string(&w,"reason",u->reason);
	write_string(&w,"description",u->description);
	write_string(&w,"source",u->source);
	ipcbus_write_key(&w,"since");
	ipcbus_write_int(&w,(int64_t)(now>u->since?now-u->since:0));
	ipcbus_write_key(&w,"wanted");
	ipcbus_write_bool(&w,u->wanted);
	ipcbus_write_key(&w,"restarting");
	ipcbus_write_bool(&w,u->restarting);
	ipcbus_write_key(&w,"deps");
	ipcbus_write_map_begin(&w);
	write_deps(&w,u,"after",DEP_AFTER,false);
	write_deps(&w,u,"wants",DEP_WANTS,false);
	write_deps(&w,u,"requires",DEP_REQUIRES,false);
	write_deps(&w,u,"conflicts",DEP_CONFLICTS,false);
	write_deps(&w,u,"before",DEP_AFTER,true);
	write_deps(&w,u,"wanted-by",DEP_WANTS,true);
	write_deps(&w,u,"required-by",DEP_REQUIRES,true);
	ipcbus_write_map_end(&w);
	if(u->ops&&u->ops->describe&&u->data)u->ops->describe(u,&w);
	ipcbus_write_map_end(&w);
	return reply_writer(call,&w);
}

/* --------------------------------------------------------- root's methods */

typedef struct job{
	const char*method;
	int(*fn)(unit*u);
}job;

static const job jobs[]={
	{"Start",unit_start},{"Stop",unit_stop},{"Restart",unit_restart},{"Reload",unit_reload},
};

/* A test boot narrows the manager's bounding set to exercise refused units. */
static int32_t on_test_drop_bounding(int b,ipcbus_call*call,
	const ipcbus_message*msg,void*ud){
	int64_t cap;
	(void)b;(void)ud;
	if(!from_root(call,msg))return 0;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"capability"),&cap)||
	   cap<0||cap>31)return reply_error(call,EINVAL,"capability is 0 to 31");
	if(prctl(PR_CAPBSET_DROP,(unsigned long)cap,0,0,0)<0)
		return reply_error(call,errno,NULL);
	return 0;
}

/*
 * What the manager holds: how many descriptors, and of what kind, so that
 * what a service costs it can be seen, and kept small.
 */
static int32_t on_test_fd_usage(int b,ipcbus_call*call,
	const ipcbus_message*msg,void*ud){
	struct rlimit limit;
	struct stat statbuf;
	ipcbus_writer writer;
	int total=0,sockets=0,pipes=0,other=0;
	(void)b;(void)ud;(void)msg;
	if(!from_root(call,msg))return 0;
	if(getrlimit(RLIMIT_NOFILE,&limit)<0)return reply_error(call,errno,NULL);
	if(limit.rlim_cur>65536)return reply_error(call,EOVERFLOW,NULL);
	for(int fd=0;fd<(int)limit.rlim_cur;fd++){
		if(fstat(fd,&statbuf)<0)continue;
		total++;
		if(S_ISSOCK(statbuf.st_mode))sockets++;
		else if(S_ISFIFO(statbuf.st_mode))pipes++;
		else other++;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"total");ipcbus_write_int(&writer,total);
	ipcbus_write_key(&writer,"socket");ipcbus_write_int(&writer,sockets);
	ipcbus_write_key(&writer,"pipe");ipcbus_write_int(&writer,pipes);
	ipcbus_write_key(&writer,"other");ipcbus_write_int(&writer,other);
	ipcbus_write_map_end(&writer);
	return reply_writer(call,&writer);
}

static int32_t on_start_bound(int connection,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	const char*name;
	unit*target;
	int error;
	(void)connection;(void)userdata;
	if(!from_root(call,msg)||!(target=request_unit(call,msg,&name)))return 0;
	if(ipcbus_view_count(msg->value)!=1)return reply_error(call,EINVAL,"the lease comes from the caller connection");
	error=service_start_bound(target,msg->bus);
	return error?reply_error(call,error,strerror(error)):0;
}

/*
 * Link an authenticated client bus to the loss of its lifetime method.
 * The owner epoch must be exactly the caller's bus; a caller cannot name
 * another connection, and the method's owner is checked again by the link.
 */
static int32_t on_watch_client(int connection,ipcbus_call*call,const ipcbus_message*msg,void*userdata){
	const char*path,*member;
	int64_t epoch;
	client_link*link;
	size_t owned = 0, unprivileged = 0;
	int watch;
	(void)connection;
	if (!userdata && !from_root(call, msg))
		return 0;
	if (userdata && !service_lease_watch_authorized(msg))
		return reply_error(call, EACCES, "caller is not authorized for a leased service");
	if(ipcbus_view_count(msg->value)!=3||
		!(path=ipcbus_view_string(ipcbus_view_get(msg->value,"path"),NULL))||!*path||
		!(member=ipcbus_view_string(ipcbus_view_get(msg->value,"member"),NULL))||!*member||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"ownerEpoch"),&epoch)||epoch<=0||
		(uint64_t)epoch!=msg->bus)
		return reply_error(call,EINVAL,"WatchClient takes {path, member, ownerEpoch} of the caller");
	if(find_client_link(msg->bus)){
		return reply_error(call,EBUSY,"that client is watched already");
	}
	for (list *node = client_links.head; node; node = list_next(node)) {
		client_link *existing = container_of(node, client_link, node);

		if (existing->uid == msg->uid)
			owned++;
		if (existing->uid)
			unprivileged++;
	}
	if (client_link_count >= CLIENT_LINK_MAX ||
	    (msg->uid && (owned >= CLIENT_LINK_UID_MAX ||
			  unprivileged >= CLIENT_LINK_UNPRIV_MAX)))
		return reply_error(call,ENOSPC,"too many client lifetime watches");
	if(!(link=calloc(1,sizeof(*link))))return reply_error(call,ENOMEM,NULL);
	link->bus=msg->bus;
	link->uid = msg->uid;
	watch=ipcbus_link_to_death(bus,path,member,msg->bus,client_gone,link);
	if(watch<0){
		int error=errno;
		free(link);
		return reply_error(call,error,strerror(error));
	}
	link->watch=watch;
	link->timer.fn=client_link_expire;
	link->timer.ctx=link;
	list_queue_push(&client_links,&link->node);
	client_link_count++;
	if(userdata)timer_arm_in(&link->timer,CLIENT_LINK_IDLE_MS);
	return 0;
}

static bool from_desktop_session(int bus,ipcbus_call*call,
	const ipcbus_message*msg){
	if(ipcbus_peer_in_unit(bus,msg,"desktop-session"))return true;
	reply_error(call,EACCES,"only desktop-session may delegate a process");
	return false;
}

static int32_t on_spawn_delegated(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*userdata){
	ipcbus_writer writer;
	const char*role,*display,*app=NULL;
	uint64_t handle=0;
	pid_t pid=-1;
	int error;
	(void)userdata;
	if(!from_desktop_session(bus,call,msg))return 0;
	role=ipcbus_view_string(ipcbus_view_get(msg->value,"role"),NULL);
	display=ipcbus_view_string(ipcbus_view_get(msg->value,"display"),NULL);
	{
		ipcbus_view value=ipcbus_view_get(msg->value,"app");
		if(value.at)app=ipcbus_view_string(value,NULL);
	}
	ipcbus_view args=ipcbus_view_get(msg->value,"args");
	ipcbus_view output=ipcbus_view_get(msg->value,"output");
	/* The message keeps the descriptor and closes it. */
	int fd=output.at?ipcbus_view_fd(output):-1;
	/* At most one of app and args, and nothing else but an output descriptor. */
	if(!role||!display||(app&&args.at)||(output.at&&fd<0)||
		ipcbus_view_count(msg->value)!=(app||args.at?3U:2U)+(output.at?1U:0U))
		return reply_error(call,EINVAL,"role and display are required");
	error=service_spawn_delegated(role,display,app,args,fd,&handle,&pid);
	if(error){
		mgr_log(LOG_ERR,"delegated %s/%s: %s",role,display,strerror(error));
		return reply_error(call,error,NULL);
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,(int64_t)handle);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_map_end(&writer);
	return reply_writer(call,&writer);
}

static int32_t on_signal_delegated(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*userdata){
	int64_t handle,signal_number;
	int error;
	(void)userdata;
	if(!from_desktop_session(bus,call,msg))return 0;
	if(ipcbus_view_count(msg->value)!=2||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"handle"),&handle)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"signal"),&signal_number)||
		handle<=0||handle>INT64_MAX||signal_number<=0||signal_number>INT_MAX)
		return reply_error(call,EINVAL,"handle and signal are required");
	error=service_signal_delegated((uint64_t)handle,(int)signal_number);
	return error?reply_error(call,error,NULL):0;
}

/* The delegated window manager may signal no app of another uid: init does it. */
static int32_t on_pause_delegated(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*userdata){
	int64_t pid,starttime;
	const char*display=NULL;
	bool pause;
	int error;
	(void)userdata;
	/* Trusted as SpawnDelegated trusts it, and only as root: a manager the session started itself. */
	bool root=!msg->uid&&ipcbus_peer_in_unit(bus,msg,"desktop-session");
	if(!root&&!ipcbus_peer_component(bus,msg,"desktop-session","wm"))
		return reply_error(call,EACCES,"only a window manager may pause an app");
	/* Only that one names its display: a delegated manager's is on record. */
	if(ipcbus_view_count(msg->value)!=(root?4U:3U)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"starttime"),&starttime)||
		!ipcbus_view_bool(ipcbus_view_get(msg->value,"pause"),&pause)||
		(root&&!(display=ipcbus_view_string(ipcbus_view_get(msg->value,"display"),NULL)))||
		pid<=0||pid>INT_MAX||starttime<0)
		return reply_error(call,EINVAL,"pid, starttime, pause and a root caller's display are required");
	error=service_pause_delegated(msg->tgid,display,(pid_t)pid,(uint64_t)starttime,pause);
	return error?reply_error(call,error,NULL):0;
}

static int32_t on_job(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	const job*j=ud;
	const char*name;
	char text[300];
	unit*u;
	int e;
	(void)b;
	if(!from_root(call,msg)||!(u=request_unit(call,msg,&name)))return 0;
	// u may be gone once it is done with, as one no file defines any more goes
	if(!(e=j->fn(u)))return 0;
	snprintf(text,sizeof(text),"%s: %s",name,
		e==EAGAIN?"it is not active":e==ENOTSUP?"it cannot be reloaded":strerror(e));
	/*
	 * A unit that could not run what it says is not a unit that is not
	 * there: it is, and what it runs is not.
	 */
	return reply_error_as(call,e,e==ENOENT?ERROR_PREFIX "Failed":error_name(e),text);
}

// what Disable and Enable pass unit_enable
static const bool enabling[2]={false,true};

static int32_t on_enable(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	const char*name=ipcbus_view_string(ipcbus_view_get(msg->value,"name"),NULL);
	char error[256];
	int e;
	(void)b;
	if(!from_root(call,msg))return 0;
	if(!name)return reply_error(call,EINVAL,"the request is {name: a unit}");
	e=unit_enable(name,*(const bool*)ud,error,sizeof(error));
	// enabling loads the units again, failing or not when they were read
	bus_sync_activators();
	return e?reply_error(call,e,error):0;
}

static int32_t on_daemon_reload(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	char error[256];
	int e;
	(void)b;(void)ud;
	if(!from_root(call,msg))return 0;
	mgr_log(LOG_DEBUG,"reloading the unit files, as uid %u asked",(unsigned)msg->uid);
	if((e=load_units(error,sizeof(error),false))){
		mgr_log(LOG_ERR,"the unit files stay as they were: %s",error);
		return reply_error(call,e,error);
	}
	bus_sync_activators();
	return 0;
}

static int32_t on_shutdown(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	static const struct{
		const char*name;
		shutdown_kind kind;
	}actions[]={
		{"poweroff",SHUTDOWN_POWEROFF},{"reboot",SHUTDOWN_REBOOT},{"halt",SHUTDOWN_HALT},
	};
	const char*action=ipcbus_view_string(ipcbus_view_get(msg->value,"action"),NULL);
	(void)b;(void)ud;
	if(!from_root(call,msg))return 0;
	for(size_t i=0;action&&i<sizeof(actions)/sizeof(*actions);i++)if(!strcmp(actions[i].name,action)){
		mgr_log(LOG_DEBUG,"%s, as uid %u asked",action,(unsigned)msg->uid);
		// answered before anything stops, so the caller hears it
		ipcbus_reply(call,0,NULL);
		shutdown_begin(actions[i].kind);
		return 0;
	}
	return reply_error(call,EINVAL,"the request is {action: poweroff, reboot or halt}");
}

/* Suspend is a power-service request; stopping the service graph would make
 * resume impossible, so the kernel handles the reversible transition. */
static int32_t on_suspend(int b,ipcbus_call*call,const ipcbus_message*msg,void*ud){
	int e;
	(void)b;(void)ud;
	if(!from_root(call,msg))return 0;
	/* The kernel power service performs the reversible transition and only then
	 * does this method acknowledge the request. */
	e=bus_kernel_call("/kernel/system","Suspend",NULL,NULL);
	if(e)return reply_error(call,e,strerror(e));
	return ipcbus_reply(call,0,NULL);
}

/* ------------------------------------------------------------- activation */

static void activation_free(activation*a){
	list_queue_remove(&activations,&a->node);
	if(a->watch>=0)(void)ipcbus_close(a->watch);
	free(a->unit);
	free(a->path);
	free(a->name);
	free(a);
}

// the callers of what waits for unit fail with e
static void activations_fail(const char*name,int e){
	for(list*l=activations.head,*next;l;l=next){
		activation*a=container_of(l,activation,node);
		next=list_next(l);
		if(strcmp(a->unit,name))continue;
		mgr_log(LOG_WARN,"%s: cannot serve %s %s: %s",a->unit,a->path,a->name,strerror(e));
		(void)ipcbus_activation_failed(a->handle,a->path,a->name,e);
		activation_free(a);
	}
}

/*
 * u is down and not coming back by itself, with callers still waiting for
 * what it was started for: one that ended well is started again for them,
 * a time or two; otherwise, or past that, they fail at once.
 */
static void activations_settle(unit*u){
	bool again=false;
	char*name;
	int e;
	// kept apart: starting may end with the unit gone
	if(!(name=strdup(u->name)))return;
	for(list*l=activations.head,*next;l;l=next){
		activation*a=container_of(l,activation,node);
		next=list_next(l);
		if(strcmp(a->unit,name))continue;
		// stopped as asked, by Stop or as what it requires went: not started again behind whoever asked it
		if(u->result==RES_SUCCESS&&u->loaded&&!u->stop_asked&&a->again<ACTIVATION_AGAIN_MAX){
			a->again++;
			again=true;
			continue;
		}
		mgr_log(LOG_WARN,"%s: cannot serve %s %s",name,a->path,a->name);
		(void)ipcbus_activation_failed(a->handle,a->path,a->name,ECONNREFUSED);
		activation_free(a);
	}
	if(again){
		mgr_log(LOG_DEBUG,"%s: starting it again for what it did not serve",name);
		if((e=unit_activate(u,NULL)))activations_fail(name,e);
	}
	free(name);
}

/*
 * Settled from the top of the loop, never from inside the change that
 * tells of it: a unit just stopped is told of before unit_set_stopped has
 * put a reload's new form in place, and starting it there would start the
 * old one, its new form then freed under the running service.
 */
static void settle_fire(mgr_timer*t);
static mgr_timer settle_timer={.fn=settle_fire};

static void settle_fire(mgr_timer*t){
	(void)t;
	for(;;){
		activation*due=NULL;
		char*name;
		unit*u;
		for(list*l=activations.head;l&&!due;l=list_next(l))
			if(container_of(l,activation,node)->settle_due)due=container_of(l,activation,node);
		if(!due)return;
		// kept apart: settling frees them, and may change the list, looked at afresh after
		name=strdup(due->unit);
		for(list*l=activations.head;l;l=list_next(l)){
			activation*a=container_of(l,activation,node);
			if(!strcmp(a->unit,due->unit)&&a!=due)a->settle_due=false;
		}
		due->settle_due=false;
		if(!name)continue;
		// gone since, its callers fail; still down and not on its way back, settled; else they wait on
		if(!(u=unit_find(name)))activations_fail(name,ECONNREFUSED);
		else if(u->status==STAT_STOPPED&&!u->restarting&&!u->restart_after_stop)activations_settle(u);
		free(name);
	}
}

static void activations_settle_soon(unit*u){
	bool any=false;
	for(list*l=activations.head;l;l=list_next(l)){
		activation*a=container_of(l,activation,node);
		if(strcmp(a->unit,u->name))continue;
		a->settle_due=any=true;
	}
	if(any&&!settle_timer.armed)timer_arm_in(&settle_timer,0);
}

// the method came: whoever waited for it has it
static void on_served(int b,int watch,const ipcbus_message*msg,void*ud){
	(void)b;(void)ud;
	if(msg->type!=IPCBUS_MSG_UP)return;
	for(list*l=activations.head;l;l=list_next(l)){
		activation*a=container_of(l,activation,node);
		if(a->watch!=watch)continue;
		activation_free(a);
		return;
	}
}

// names one unit waits to be started for, past which a caller is turned away, as anyone may call
#define ACTIVATIONS_MAX 64
// how long one is kept unserved: callers wait IPCBUS_ACTIVATE_TIMEOUT_MS at most, and a moment more
#define ACTIVATION_KEEP_MS (IPCBUS_ACTIVATE_TIMEOUT_MS+1000)

/*
 * Let go once no caller can still wait on the asking: one that is never
 * served, as a method the unit has not got that anyone may call for, would
 * else hold its place for as long as the unit runs, and so, sixty-four of
 * them, turn away every caller after. Callers still waiting are failed,
 * and the one who comes after has the kernel ask anew.
 */
static void activations_expire(mgr_timer*t){
	uint64_t now=now_ms(),next=0;
	for(list*l=activations.head,*after;l;l=after){
		activation*a=container_of(l,activation,node);
		after=list_next(l);
		if(now-a->asked_ms>=ACTIVATION_KEEP_MS){
			mgr_log(LOG_INFO,"%s: %s %s was not served in time",a->unit,a->path,a->name);
			/*
			 * Failed, not only forgotten: callers coming one after another
			 * keep the kernel from asking again while any waits, and would
			 * else wait on what nothing here remembers.
			 */
			(void)ipcbus_activation_failed(a->handle,a->path,a->name,ETIMEDOUT);
			activation_free(a);
		}else if(!next||a->asked_ms+ACTIVATION_KEEP_MS<next)next=a->asked_ms+ACTIVATION_KEEP_MS;
	}
	if(next)timer_arm_in(t,(int)(next-now));
}

static mgr_timer expire_timer={.fn=activations_expire};

static activation*activation_add(int handle,const char*name,const char*path,const char*method){
	activation*a;
	size_t n=0;
	int e;
	for(list*l=activations.head;l;l=list_next(l)){
		a=container_of(l,activation,node);
		// every call to it asks again; once is enough, kept for as long as the latest asking
		if(a->handle==handle&&!strcmp(a->path,path)&&!strcmp(a->name,method)){
			a->asked_ms=now_ms();
			return a;
		}
		if(!strcmp(a->unit,name))n++;
	}
	if(n>=ACTIVATIONS_MAX){
		errno=EBUSY;
		return NULL;
	}
	if(!(a=calloc(1,sizeof(*a))))return NULL;
	a->handle=handle;
	a->watch=-1;
	if(!(a->unit=strdup(name))||!(a->path=strdup(path))||!(a->name=strdup(method))){
		free(a->unit);
		free(a->path);
		free(a->name);
		free(a);
		return NULL;
	}
	a->asked_ms=now_ms();
	list_queue_push(&activations,&a->node);
	// told when it is there, at once if it is already; unwatched, nothing would ever tell
	if((a->watch=ipcbus_watch_method(bus,path,method,on_served,NULL))<0){
		e=errno;
		activation_free(a);
		errno=e;
		return NULL;
	}
	if(!expire_timer.armed)timer_arm_in(&expire_timer,ACTIVATION_KEEP_MS);
	return a;
}

static activator*activator_by_handle(int handle){
	for(list*l=activators.head;l;l=list_next(l)){
		activator*a=container_of(l,activator,node);
		if(a->handle==handle)return a;
	}
	return NULL;
}

static void on_activate(int b,int handle,const ipcbus_message*msg,void*ud){
	// looked up by handle: one closed while its message waited is gone, not freed memory
	activator*act=activator_by_handle(handle);
	char*name;
	unit*u;
	int e;
	(void)b;(void)ud;
	if(msg->type!=IPCBUS_MSG_ACTIVATE||!msg->path||!msg->name||!act)return;
	if(!(u=unit_find(act->unit))){
		mgr_log(LOG_WARN,"%s %s: no unit %s to serve it",msg->path,msg->name,act->unit);
		(void)ipcbus_activation_failed(handle,msg->path,msg->name,ENOENT);
		return;
	}
	if(u->status==STAT_RUNNING){
		(void)ipcbus_activation_failed(handle,msg->path,msg->name,ENOENT);
		return;
	}
	// kept apart: starting may end with the unit, and act, gone
	if(!(name=strdup(u->name)))return;
	/*
	 * Waiting before it starts, so a start that fails at once is heard; and
	 * waiting while it runs too, as one about to end when it gave up the
	 * method is, so what becomes of it is heard all the same.
	 */
	if(!activation_add(handle,name,msg->path,msg->name)){
		(void)ipcbus_activation_failed(handle,msg->path,msg->name,errno>0&&errno<512?errno:ENOMEM);
		free(name);
		return;
	}
	if(u->status!=STAT_RUNNING){
		mgr_log(LOG_DEBUG,"%s: starting it for %s %s",u->name,msg->path,msg->name);
		if((e=unit_activate(u,NULL)))activations_fail(name,e);
	}
	free(name);
}

static void activator_free(activator*a){
	for(list*l=activations.head,*next;l;l=next){
		activation*w=container_of(l,activation,node);
		next=list_next(l);
		if(w->handle!=a->handle)continue;
		/*
		 * Told while it is still the activator, which only it may: the
		 * kernel asks nobody else while one asked has not answered, and
		 * whoever takes the prefix next would never be.
		 */
		(void)ipcbus_activation_failed(w->handle,w->path,w->name,ECONNRESET);
		activation_free(w);
	}
	(void)ipcbus_close(a->handle);
	list_queue_remove(&activators,&a->node);
	free(a->unit);
	free(a->prefix);
	free(a);
}

/*
 * A prefix belongs to the service: the account it runs as may make names
 * there, as it must to serve what it is activated for, and nobody else
 * may. A unit whose account cannot be resolved keeps the prefix as root's
 * alone; it cannot start as that account either, so this fails closed.
 */
int bus_protect_unit(unit*u){
	char**prefixes=service_bus_prefixes(u);
	char**owned=service_bus_owned(u);
	uid_t uid=0;
	gid_t gid=-1;
	int64_t group;
	int e;
	if((!prefixes||!prefixes[0])&&(!owned||!owned[0]))return 0;
	if((e=service_bus_account(u,&uid,&gid)))uid=0,gid=-1;
	// gid_t has no sign: its -1 widens to a group, not to none
	group=gid==(gid_t)-1?-1:(int64_t)gid;
	for(size_t i=0;prefixes&&prefixes[i];i++){
		if(bus<0)return ENOTCONN;
		if(ipcbus_set_policy(bus,prefixes[i],uid,group)<0)
			return errno;
	}
	for(size_t i=0;owned&&owned[i];i++){
		if(bus<0)return ENOTCONN;
		if(ipcbus_set_policy(bus,owned[i],uid,group)<0)
			return errno;
	}
	return 0;
}

int bus_add_activator(unit*u,const char*prefix){
	activator*a;
	int e;
	if(bus<0)return ENOTCONN;
	for(list*l=activators.head;l;l=list_next(l)){
		a=container_of(l,activator,node);
		if(strcmp(a->prefix,prefix))continue;
		if(!strcmp(a->unit,u->name))return 0;
		mgr_log(LOG_WARN,"%s: %s is %s's to activate already",u->name,prefix,a->unit);
		return EEXIST;
	}
	if(!(a=calloc(1,sizeof(*a))))return ENOMEM;
	if(!(a->unit=strdup(u->name))||!(a->prefix=strdup(prefix))){
		free(a->unit);
		free(a);
		return ENOMEM;
	}
	if((a->handle=ipcbus_activator(bus,prefix,on_activate,NULL))<0){
		e=errno;
		mgr_log(LOG_WARN,"%s: cannot activate it for %s: %s",u->name,prefix,strerror(e));
		free(a->unit);
		free(a->prefix);
		free(a);
		return e;
	}
	list_queue_push(&activators,&a->node);
	mgr_log(LOG_DEBUG,"%s: activated for %s",u->name,prefix);
	return 0;
}

void bus_remove_activators(unit*u){
	for(list*l=activators.head,*next;l;l=next){
		activator*a=container_of(l,activator,node);
		next=list_next(l);
		if(!strcmp(a->unit,u->name))activator_free(a);
	}
}

// the prefixes u is activated for, as its definition says now or once a reload is in place
static char**unit_prefixes(unit*u){
	if(!u->loaded)return NULL;
	return service_bus_prefixes(u->pending?:u);
}

typedef struct reservation{
	list node;
	char*path;
	char*unit;
}reservation;

static list_queue reservations=list_queue_initiator;
static list_queue prepared_reservations=list_queue_initiator;

static reservation*find_reservation(list_queue*queue,const char*path){
	for(list*node=queue->head;node;node=list_next(node)){
		reservation*entry=container_of(node,reservation,node);
		if(!strcmp(entry->path,path))return entry;
	}
	return NULL;
}

static void release_reservation(reservation*entry){
	for(unsigned attempt=0;attempt<2;attempt++){
		uint64_t generation;
		if(ipcbus_reserve_path(bus,entry->path,entry->unit,&generation)<0)return;
		if(ipcbus_release_path(bus,entry->path,entry->unit,generation)==0)return;
		if(errno!=ESTALE)return;
	}
}

static void discard_reservations(list_queue*queue,list_queue*keep){
	list*node;
	while((node=list_queue_pop(queue))){
		reservation*entry=container_of(node,reservation,node);
		if(!find_reservation(keep,entry->path))release_reservation(entry);
		free(entry->path);
		free(entry->unit);
		free(entry);
	}
}

int bus_prepare_reservations(list_queue*staged){
	int result=0;
	for(list*node=staged->head;node&&!result;node=list_next(node)){
		unit*owned=container_of(node,unit,node);
		char**paths=service_bus_owned(owned);
		for(size_t index=0;paths&&paths[index];index++){
			reservation*entry;
			entry = find_reservation(&prepared_reservations, paths[index]);
			if (entry) {
				mgr_log(LOG_ERR, "%s: bus-own path %s already belongs to %s",
					owned->name, paths[index], entry->unit);
				result = EEXIST;
				break;
			}
			if(!(entry=calloc(1,sizeof(*entry)))){result=ENOMEM;break;}
			entry->path=strdup(paths[index]);
			entry->unit=strdup(owned->name);
			if(!entry->path||!entry->unit){
				free(entry->path);free(entry->unit);free(entry);
				result=ENOMEM;break;
			}
			if(ipcbus_reserve_path(bus,entry->path,entry->unit,NULL)<0){
				result=errno;
				mgr_log(LOG_ERR, "%s: cannot reserve bus-own path %s: %s",
					owned->name, entry->path, strerror(result));
				free(entry->path);free(entry->unit);free(entry);
				break;
			}
			list_queue_push(&prepared_reservations,&entry->node);
		}
	}
	if(result)discard_reservations(&prepared_reservations,&reservations);
	return result;
}

void bus_reserve_units(void){
	discard_reservations(&reservations,&prepared_reservations);
	reservations=prepared_reservations;
	prepared_reservations=(list_queue)list_queue_initiator;
}

int bus_manager_fd(void){return bus;}

int bus_bind_unit(unit*target,int manager,int recipient,uint64_t lease_bus){
	char**paths=service_bus_owned(target);
	struct ipcbus_info info;
	if(!lease_bus){
		if(ipcbus_sys_ctl(manager,IPCBUS_CTL_INFO,&info)<0)return errno;
		lease_bus=info.bus;
	}
	for(size_t index=0;paths&&paths[index];index++){
		uint64_t generation;
		if(ipcbus_reserve_path(manager,paths[index],target->name,&generation)<0)return errno;
		if(ipcbus_bind_path(manager,paths[index],recipient,lease_bus,generation)<0)return errno;
	}
	return 0;
}

void bus_sync_activators(void){
	// what is no longer asked for goes, and only that: callers waiting on the rest keep waiting
	for(list*l=activators.head,*next;l;l=next){
		activator*a=container_of(l,activator,node);
		unit*u=unit_find(a->unit);
		next=list_next(l);
		if(!u||!strv_has(unit_prefixes(u),a->prefix))activator_free(a);
	}
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		char**prefixes=unit_prefixes(u);
		for(size_t i=0;prefixes&&prefixes[i];i++)(void)bus_add_activator(u,prefixes[i]);
	}
}

/* ---------------------------------------------------------------- changes */

void bus_unit_changed(unit*u){
	ipcbus_writer w;
	lease_unit_changed(u);
	if(changed>=0){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		write_string(&w,"name",u->name);
		write_string(&w,"status",unit_status_name(u->status));
		write_string(&w,"result",unit_result_name(u->result));
		ipcbus_write_map_end(&w);
		if(!w.error)(void)ipcbus_send_channel_writer(changed,&w);
		ipcbus_writer_fini(&w);
	}
	if(!activations.head)return;
	/*
	 * Down and not on its way back, it serves nothing it was started for
	 * and did not serve: failed or skipped, or stopped with nobody wanting
	 * it any more, as one stopped before it began, its callers fail at once.
	 * One that ended well, as one does that gave its methods up for lack
	 * of callers just as one came, is started again for them, a time or
	 * two. On its way back anyway, to be started again for a start asked
	 * for while it stopped, or by its restart policy, its callers wait.
	 */
	else if(u->status==STAT_STOPPED&&!u->restarting&&!u->restart_after_stop)
		activations_settle_soon(u);
}

/* -------------------------------------------------------------------- bus */

static void on_bus(void*ctx,uint32_t events){
	(void)ctx;(void)events;
	if(ipcbus_poll(bus,0)<0&&errno!=EINTR&&errno!=EAGAIN)
		mgr_log(LOG_WARN,"IPCBUS: %s",strerror(errno));
}

void bus_delegated_changed(uint64_t handle,pid_t pid,int status){
	ipcbus_writer writer;
	if(delegated_changed<0)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,(int64_t)handle);
	ipcbus_write_key(&writer,"pid");ipcbus_write_int(&writer,pid);
	ipcbus_write_key(&writer,"status");ipcbus_write_int(&writer,status);
	ipcbus_write_map_end(&writer);
	if(!writer.error)(void)ipcbus_send_channel_writer(delegated_changed,&writer);
	ipcbus_writer_fini(&writer);
}

static int method(const char*name,ipcbus_method_cb cb,void*ud){
	if(ipcbus_create_method(bus,ESYSMGR_BUS_PATH,name,cb,ud)>=0)return 0;
	mgr_log(LOG_ERR,"cannot serve %s %s: %s",ESYSMGR_BUS_PATH,name,strerror(errno));
	return errno;
}

/* ------------------------------------------------------- what is the kernel's */

int bus_kernel_call_with(const char*path,const char*method_name,const ipcbus_value*args){
	ipcbus_result res={0};
	int r=0;
	if(bus<0)return ENOTCONN;
	// a kernel method answers in the calling task, at once: init waits on nobody
	if(ipcbus_call_method(bus,path,method_name,args,&res)<0)r=errno;
	else{
		if(res.status<0)r=(int)-res.status;
		ipcbus_result_release(bus,&res);
	}
	return r;
}

int bus_kernel_call(const char*path,const char*method_name,const char*key,const char*value){
	ipcbus_value*args=NULL;
	int r;
	if(key){
		args=ipcbus_value_map();
		ipcbus_value_set(args,key,ipcbus_value_string(value));
	}
	r=bus_kernel_call_with(path,method_name,args);
	ipcbus_value_free(args);
	return r;
}

bool bus_object_exists(const char*path){
	ipcbus_result res={0};
	bool exists;
	if(bus<0||ipcbus_list(bus,path,&res)<0)return false;
	exists=res.status>=0&&ipcbus_view_count(res.value)>0;
	ipcbus_result_release(bus,&res);
	return exists;
}

int bus_init(void){
	int e, lease_method;
	if(bus>=0)return 0;
	if((bus=ipcbus_create())<0){
		e=errno;
		mgr_log(LOG_ERR,"no IPCBUS: %s",strerror(e));
		return e;
	}
	// nobody else makes names where the manager's are
	if(ipcbus_set_policy(bus,ESYSMGR_BUS_PATH,0,-1)<0)
		mgr_log(LOG_WARN,"cannot keep %s to root: %s",ESYSMGR_BUS_PATH,strerror(errno));
	ipcbus_set_mode(bus,0777);
	if((e=method("List",on_list,NULL))||(e=method("Get",on_get,NULL)))goto fail;
	e = method("WatchLeaseClient", on_watch_client, (void *)1);
	if (e)
		goto fail;
	e = method("ReleaseLease", lease_release, NULL);
	if (e)
		goto fail;
	e = method("ReleaseLeases", lease_release_all, NULL);
	if (e)
		goto fail;
	lease_method = ipcbus_create_method_ex(bus, ESYSMGR_BUS_PATH, "AcquireLease",
					       IPCBUS_REG_CANCEL, lease_acquire, NULL);
	if (lease_method < 0 || ipcbus_method_on_cancel(lease_method, lease_cancel) < 0) {
		e = errno;
		goto fail;
	}
	if((changed=ipcbus_create_channel(bus,ESYSMGR_BUS_PATH,"UnitChanged"))<0){
		e=errno;
		mgr_log(LOG_ERR,"cannot send %s UnitChanged: %s",ESYSMGR_BUS_PATH,strerror(e));
		goto fail;
	}
	if((client_deaths=ipcbus_create_channel(bus,ESYSMGR_BUS_PATH,"ClientDeath"))<0){
		e=errno;
		mgr_log(LOG_ERR,"cannot send %s ClientDeath: %s",ESYSMGR_BUS_PATH,strerror(e));
		goto fail;
	}
	if(ipcbus_chmod(client_deaths,0700)<0){
		e=errno;
		mgr_log(LOG_ERR,"cannot protect %s ClientDeath: %s",ESYSMGR_BUS_PATH,strerror(e));
		goto fail;
	}
	/* Only the desktop-session service account may read child exits. */
	if(ipcbus_set_mode(bus,0400)<0){
		e=errno;
		goto fail;
	}
	delegated_changed=ipcbus_create_channel(bus,ESYSMGR_BUS_PATH,"DelegatedChanged");
	if(delegated_changed<0||ipcbus_chown(delegated_changed,950,950)<0||
	   ipcbus_set_mode(bus,0777)<0){
		e=errno;
		goto fail;
	}
	if((e=method("SpawnDelegated",on_spawn_delegated,NULL))||
		(e=method("SignalDelegated",on_signal_delegated,NULL))||
		(e=method("PauseDelegated",on_pause_delegated,NULL)))goto fail;
	// the kernel refuses these to anyone but root
	ipcbus_set_mode(bus,0700);
	for(size_t i=0;i<sizeof(jobs)/sizeof(*jobs);i++)if((e=method(jobs[i].method,on_job,(void*)&jobs[i])))goto fail;
	if((e=method("StartBound",on_start_bound,NULL)))goto fail;
	if((e=method("WatchClient",on_watch_client,NULL)))goto fail;
	if((e=method("Enable",on_enable,(void*)&enabling[1]))||(e=method("Disable",on_enable,(void*)&enabling[0]))||
		(e=method("DaemonReload",on_daemon_reload,NULL))||(e=method("Shutdown",on_shutdown,NULL))||
		(e=method("Suspend",on_suspend,NULL)))goto fail;
	if(test_boot||test_mode){
		e=method("TestDropBounding",on_test_drop_bounding,NULL);
		if(e)goto fail;
		e=method("TestFdUsage",on_test_fd_usage,NULL);
		if(e)goto fail;
	}
	if((e=sessions_init(bus)))goto fail;
	block_event_retry.fn=block_event_retry_fire;
	if(ipcbus_subscribe(bus,"/kernel/uevent","Events",on_block_event,NULL)<0)
		mgr_log(LOG_WARN,"cannot watch block events for conditional units: %s",strerror(errno));
	if(!watch_fd(bus,EPOLLIN,on_bus,NULL)){
		e=ENOMEM;
		goto fail;
	}
	unit_on_change=bus_unit_changed;
	bus_sync_activators();
	return 0;
	fail:
	ipcbus_destroy(bus);
	bus=changed=client_deaths=delegated_changed=-1;
	return e;
}
