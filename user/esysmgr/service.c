/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Services
 *
 *   service:
 *     mode: once | daemon | foreground      (required)
 *     watchdog: seconds                    restarts it if no heartbeat arrives
 *     startup-pipe: bool                    ready once it writes "OK\n" to
 *                                           the descriptor ESYSMGR_STARTUP_FD
 *     console: null | log | path | /a/path  where its output goes; log is
 *                                           logd, path the console
 *     environs: {NAME: value}
 *     working-directory: /path              its user's home otherwise
 *     umask: 022
 *     no-new-privileges: bool                 true for non-root unless said otherwise
 *     capabilities: [net_raw, ...]          carried through exec and kept
 *     limits: {nofile: N | [soft, hard], core: ..., ...}
 *     session-scopes: bool                 may make scopes for user processes
 *     bus-activate: [/ipcbus/prefix]        started when a method under one
 *                                           is called and nobody serves it
 *     bus-prefix: [/ipcbus/prefix]          published by it, not started for
 *     bus-group: group                      who else may publish under its
 *                                           bus prefixes, the group it runs
 *                                           as unless said
 *     actions:
 *       start-pre | start | start-post | stop-pre | stop | stop-post |
 *       restart | reload:
 *         command: "a shell like line" | execute: [argv]
 *         user, group, uid, gid             who it runs as
 *         stop-sig, kill-sig                TERM and KILL unless said
 *         success-status: [0, ...]          what exit codes are success
 *         error-ok: bool                    every one is
 *
 * once runs start to its end and is then started; daemon is running once
 * start ends well, whatever it left behind being the service; foreground
 * is running as soon as start is, or once it says it is ready, and its
 * end is the service's. Every process of a service is in its own control
 * group, so stopping it, which is stop or else stop-sig to all of them,
 * then kill-sig once its stopping timeout passes, leaves nothing behind.
 * reload and restart run beside what is up, which stays up: a restart
 * asked for of one with no restart action is a stop and a start.
 */
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/epoll.h>
#include<sys/auxmac.h>
#include<sys/capability.h>
#include<sys/pidfd.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<ipcbus.h>
#include<ipcbus-value.h>
#include<pkgd/builtin.h>
#include"delegated-args.h"
#include"esysmgr.h"

#define LIFETIME_READY "/run/esysmgr-lifetime-ready"
#define LIFETIME_GO "/run/esysmgr-lifetime-go"
#define LIFETIME_ACK "/run/esysmgr-lifetime-ack"
static bool lifetime_hook_done;

typedef enum svc_mode{
	MODE_ONCE,
	MODE_DAEMON,
	MODE_FOREGROUND,
}svc_mode;

typedef enum svc_console{
	CON_NULL,
	CON_LOG,
	CON_PATH,
}svc_console;

enum stage{
	ST_START_PRE,
	ST_START,
	ST_START_POST,
	ST_STOP_PRE,
	ST_STOP,
	ST_STOP_POST,
	ST_RESTART,
	ST_RELOAD,
	ST_COUNT,
	ST_NONE=-1,
};

static const char*const stage_names[ST_COUNT]={
	"start-pre","start","start-post","stop-pre","stop","stop-post","restart","reload",
};

/*
 * How long the manager waits for a child to exec: it is told at once why it
 * could not, and the descriptor it would wait for is not kept for a service
 * that is up. A child that does not get that far, stopped before it execs,
 * is heard of when it ends.
 */
#define EXEC_WAIT_MS 500

typedef struct svc_action{
	char**argv;
	char*user;
	char*group;
	int stop_sig;
	int kill_sig;
	bool error_ok;
	uint8_t success[32];
}svc_action;

#define LIMITS_MAX 16

typedef struct delegated_role{
	char*name;
	char*path;
	char*component;
	uid_t uid;
	gid_t gid;
	gid_t groups[32];
	size_t group_count;
	uint64_t capabilities;
	bool app;
}delegated_role;

typedef struct service{
	svc_mode mode;
	bool role_service;
	bool role_none;
	bool grants_admin;
	bool grants_accessibility;
	bool grants_app_events;
	bool startup_pipe;
	uint64_t watchdog;
	svc_console console;
	char*console_path;
	char**environ;
	char*workdir;
	char domain[48];
	bool has_umask;
	mode_t umask;
	bool no_new_privs;
	bool has_no_new_privs;
	uint64_t capabilities;
	bool has_capabilities;
	uint64_t bounding;
	bool has_bounding;
	struct{
		int resource;
		struct rlimit limit;
	}limits[LIMITS_MAX];
	size_t nlimits;
	int test_fail;
	char**bus_activate;
	// prefixes it publishes under without being activated for them
	char**bus_prefix;
	// the group let into its prefixes, when not the one it runs as
	char*bus_group;
	// this service starts processes for users and may make session scopes
	bool session_scopes;
	char**bus_own;
	bool bus_lease;
	bool lease_managed;
	uint64_t lease_idle;
	uid_t lease_uids[16];
	gid_t lease_gids[16];
	size_t lease_uid_count,lease_gid_count;
	uint64_t lease_capabilities;
	uint64_t lease_bus;
	/* The authenticated client bus that keeps this bound service alive. */
	uint64_t client_bus;
	delegated_role*delegated_roles;
	size_t delegated_role_count;
	svc_action*actions[ST_COUNT];

	// what it is doing
	cgroup_watch*cg;
	int stage;
	pid_t stage_pid;
	pid_t main_pid;
	// how the main process last ended, as waitpid tells it; -1 before it has
	int main_status;
	/*
	 * The read ends of the pipes each tells why it could not exec, read once
	 * it has ended, never waited on: a child stopped before exec, by a user
	 * it runs as, would otherwise hold the manager still.
	 */
	int stage_exec_fd,main_exec_fd;
	watch*exec_w;
	/*
	 * What a child said on that pipe, kept so that a child that has already
	 * said it is told of again when it is reaped.
	 */
	int stage_exec_error,main_exec_error;
	unit_result outcome;
	bool stopping;
	// what is left was told to stop, with stop-sig
	bool stop_sent;
	// the stage of starting that was running was told to end
	bool stage_cut;
	// it got as far as started or running, so stop has something to undo
	bool up;
	int ready_fd;
	watch*ready_w;
	int watchdog_fd;
	watch*watchdog_w;
	char ready_buf[8];
	size_t ready_len;
	int log_write[2];
	mgr_timer kill_timer;
	// while what is left is told to go, telling what forked as it was, once each
	mgr_timer term_timer;
	mgr_timer watchdog_timer;
	pid_t*told;
	size_t ntold,told_cap;
}service;

enum {
	FAIL_NONE,
	FAIL_CGROUP,
	FAIL_CGROUP_CREATE,
	FAIL_CAPABILITIES,
	FAIL_SECUREBITS,
	FAIL_NO_NEW_PRIVS,
	FAIL_UID_IDENTITY,
	FAIL_GID_IDENTITY,
	FAIL_READY_WATCH,
};

/* A non-root unit may not regain privileges through root or set-id exec. */
#define SERVICE_SECUREBITS                                                     \
	(SECBIT_NOROOT | SECBIT_NOROOT_LOCKED | SECBIT_NO_SETUID_FIXUP |       \
	 SECBIT_NO_SETUID_FIXUP_LOCKED)

#define SVC(u) ((service*)(u)->data)

static void close_watchdog_pipe(service*s);
static void close_watchdog(service*s);

static void action_free(svc_action*a){
	if(!a)return;
	strv_free(a->argv);
	free(a->user);
	free(a->group);
	free(a);
}

static void service_free(unit*u){
	service*s=SVC(u);
	if(s){
		for(size_t i=0;i<s->delegated_role_count;i++){
			free(s->delegated_roles[i].name);
			free(s->delegated_roles[i].path);
			free(s->delegated_roles[i].component);
		}
	}
	if(!s)return;
	// down by now, its timers cancelled when it stopped; never left to fire on what is freed
	timer_cancel(&s->kill_timer);
	timer_cancel(&s->term_timer);
	close_watchdog(s);
	unwatch(s->exec_w);
	if(s->stage_exec_fd>=0)close(s->stage_exec_fd);
	if(s->main_exec_fd>=0)close(s->main_exec_fd);
	free(s->told);
	for(int i=0;i<ST_COUNT;i++)action_free(s->actions[i]);
	free(s->console_path);
	strv_free(s->environ);
	free(s->workdir);
	strv_free(s->bus_activate);
	strv_free(s->bus_prefix);
	free(s->bus_group);
	strv_free(s->bus_own);
	free(s->delegated_roles);
	free(s);
	u->data=NULL;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static int parse_signal(const cfg*c,int*sig,const char*what,const char*name,char*error,size_t len){
	const char*s=cfg_str(c);
	if(!c)return 0;
	if(!s||(*sig=signal_number(s))<0)FAIL("%s: %s is not a signal",name,what);
	return 0;
}

static int parse_action(unit*u,const cfg*c,svc_action**out,char*error,size_t len){
	svc_action*a;
	const cfg*v;
	long n;
	if(c->kind!=CFG_MAP)FAIL("%s: an action is a map",u->name);
	if(!(a=calloc(1,sizeof(*a))))return ENOMEM;
	*out=a;
	a->stop_sig=SIGTERM;
	a->kill_sig=SIGKILL;
	a->success[0]=1;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		v=c->items[i];
		// each of these has two names, of which an action has one
		if((!strcmp(key,"command")||!strcmp(key,"execute"))&&a->argv)FAIL("%s: an action has command or execute, not both",u->name);
		if((!strcmp(key,"user")||!strcmp(key,"uid"))&&a->user)FAIL("%s: an action has user or uid, not both",u->name);
		if((!strcmp(key,"group")||!strcmp(key,"gid"))&&a->group)FAIL("%s: an action has group or gid, not both",u->name);
		if(!strcmp(key,"command")){
			if(!cfg_str(v)||!(a->argv=split_command(cfg_str(v))))FAIL("%s: command is not a command line",u->name);
		}else if(!strcmp(key,"execute")){
			if(!(a->argv=cfg_strings(v))||!a->argv[0])FAIL("%s: execute is a list of arguments",u->name);
		}else if(!strcmp(key,"user")||!strcmp(key,"uid")){
			if(!cfg_str(v)||!(a->user=strdup(cfg_str(v))))FAIL("%s: %s is a user",u->name,key);
		}else if(!strcmp(key,"group")||!strcmp(key,"gid")){
			if(!cfg_str(v)||!(a->group=strdup(cfg_str(v))))FAIL("%s: %s is a group",u->name,key);
		}else if(!strcmp(key,"stop-sig")){
			if(parse_signal(v,&a->stop_sig,key,u->name,error,len))return EINVAL;
		}else if(!strcmp(key,"kill-sig")){
			if(parse_signal(v,&a->kill_sig,key,u->name,error,len))return EINVAL;
		}else if(!strcmp(key,"error-ok")){
			if(!cfg_bool(v,&a->error_ok))FAIL("%s: error-ok is true or false",u->name);
		}else if(!strcmp(key,"success-status")){
			const cfg one={.kind=CFG_LIST,.count=1,.items=(cfg**)&v};
			const cfg*list=v->kind==CFG_LIST?v:&one;
			for(size_t j=0;j<list->count;j++){
				if(!cfg_long(list->items[j],&n)||n<0||n>255)FAIL("%s: success-status is exit codes",u->name);
				a->success[n/8]|=(uint8_t)(1<<(n%8));
			}
		}else FAIL("%s: an action has no %s",u->name,key);
	}
	if(!a->argv)FAIL("%s: an action needs a command or execute",u->name);
	return 0;
}

static const struct{
	const char*name;
	int resource;
}limit_names[]={
	{"cpu",RLIMIT_CPU},{"fsize",RLIMIT_FSIZE},{"data",RLIMIT_DATA},{"stack",RLIMIT_STACK},
	{"core",RLIMIT_CORE},{"rss",RLIMIT_RSS},{"nproc",RLIMIT_NPROC},{"nofile",RLIMIT_NOFILE},
	{"memlock",RLIMIT_MEMLOCK},{"as",RLIMIT_AS},{"locks",RLIMIT_LOCKS},
	{"sigpending",RLIMIT_SIGPENDING},{"msgqueue",RLIMIT_MSGQUEUE},{"nice",RLIMIT_NICE},
	{"rtprio",RLIMIT_RTPRIO},{"rttime",RLIMIT_RTTIME},
};

static bool limit_value(const cfg*c,rlim_t*out){
	long n;
	if(cfg_str(c)&&!strcmp(cfg_str(c),"infinity")){
		*out=RLIM_INFINITY;
		return true;
	}
	if(!cfg_long(c,&n)||n<0)return false;
	*out=(rlim_t)n;
	return true;
}

static int parse_limits(unit*u,service*s,const cfg*c,char*error,size_t len){
	if(c->kind!=CFG_MAP)FAIL("%s: limits is a map",u->name);
	for(size_t i=0;i<c->count;i++){
		const cfg*v=c->items[i];
		size_t k;
		for(k=0;k<sizeof(limit_names)/sizeof(*limit_names);k++)if(!strcmp(limit_names[k].name,c->keys[i]))break;
		if(k==sizeof(limit_names)/sizeof(*limit_names)||s->nlimits>=LIMITS_MAX)FAIL("%s: there is no limit %s",u->name,c->keys[i]);
		s->limits[s->nlimits].resource=limit_names[k].resource;
		if(v->kind==CFG_LIST&&v->count==2){
			if(!limit_value(v->items[0],&s->limits[s->nlimits].limit.rlim_cur)||
				!limit_value(v->items[1],&s->limits[s->nlimits].limit.rlim_max))FAIL("%s: limit %s is [soft, hard]",u->name,c->keys[i]);
		}else{
			if(!limit_value(v,&s->limits[s->nlimits].limit.rlim_cur))FAIL("%s: limit %s is a number",u->name,c->keys[i]);
			s->limits[s->nlimits].limit.rlim_max=s->limits[s->nlimits].limit.rlim_cur;
		}
		s->nlimits++;
	}
	return 0;
}

static const struct{
	const char*name;
	unsigned number;
}capability_names[]={
	{"chown",0},{"dac_override",1},{"dac_read_search",2},{"fowner",3},
	{"fsetid",4},{"kill",5},{"setgid",6},{"setuid",7},{"setpcap",8},
	{"linux_immutable",9},{"net_bind_service",10},{"net_broadcast",11},
	{"net_admin",12},{"net_raw",13},{"ipc_lock",14},{"ipc_owner",15},
	{"sys_module",16},{"sys_rawio",17},{"sys_chroot",18},
	{"sys_ptrace",19},{"sys_pacct",20},{"sys_admin",21},{"sys_boot",22},
	{"sys_nice",23},{"sys_resource",24},{"sys_time",25},
	{"sys_tty_config",26},{"mknod",27},{"lease",28},{"audit_write",29},
	{"audit_control",30},{"setfcap",31},{"mac_override",32},
	{"mac_admin",33},{"audit_read",37},{"perfmon",38},{"bpf",39},
	{"checkpoint_restore",40},
};

static int parse_capabilities(unit*u,uint64_t*mask,const cfg*c,char*error,
	size_t len){
	char**names;
	if(!(names=cfg_strings(c)))FAIL("%s: capabilities is a list of names",u->name);
	for(size_t i=0;names[i];i++){
		const char*name=names[i];
		size_t j;
		for(j=0;j<sizeof(capability_names)/sizeof(*capability_names);j++)
			if(!strcmp(name,capability_names[j].name))break;
		if(j==sizeof(capability_names)/sizeof(*capability_names)){
			char unknown[64];
			strlcpy(unknown,name,sizeof(unknown));
			strv_free(names);
			FAIL("%s: there is no capability %s",u->name,unknown);
		}
		*mask|=1ULL<<capability_names[j].number;
	}
	strv_free(names);
	return 0;
}

static int parse_lease_allow(unit*u,service*s,const cfg*c,char*error,size_t len){
	bool declared=false;
	if(c->kind!=CFG_MAP)FAIL("%s: lease-allow is a map",u->name);
	for(size_t i=0;i<c->count;i++){
		const cfg*values=c->items[i];
		if(values->kind!=CFG_LIST||!values->count)
			FAIL("%s: lease-allow %s is a nonempty list",u->name,c->keys[i]);
		declared=true;
		if(!strcmp(c->keys[i],"uids")){
			for(size_t j=0;j<values->count;j++){
				uid_t uid;
				long number;
				const char*name=cfg_str(values->items[j]);
				if(s->lease_uid_count>=sizeof(s->lease_uids)/sizeof(*s->lease_uids))
					FAIL("%s: lease-allow has too many UIDs",u->name);
				if(cfg_long(values->items[j],&number)){
					if(number<0||(unsigned long)number>=UINT32_MAX)
						FAIL("%s: lease-allow UID is out of range",u->name);
					uid=(uid_t)number;
				}else if(!name||lookup_user(name,&uid,NULL,NULL))
					FAIL("%s: lease-allow UID %s is unknown",u->name,name?:"(missing)");
				s->lease_uids[s->lease_uid_count++]=uid;
			}
		}else if(!strcmp(c->keys[i],"groups")){
			for(size_t j=0;j<values->count;j++){
				gid_t gid;
				long number;
				const char*name=cfg_str(values->items[j]);
				if(s->lease_gid_count>=sizeof(s->lease_gids)/sizeof(*s->lease_gids))
					FAIL("%s: lease-allow has too many groups",u->name);
				if(cfg_long(values->items[j],&number)){
					if(number<0||(unsigned long)number>=UINT32_MAX)
						FAIL("%s: lease-allow group is out of range",u->name);
					gid=(gid_t)number;
				}else if(!name||lookup_group(name,&gid))
					FAIL("%s: lease-allow group %s is unknown",u->name,name?:"(missing)");
				s->lease_gids[s->lease_gid_count++]=gid;
			}
		}else if(!strcmp(c->keys[i],"capabilities")){
			char**names=cfg_strings(values);
			if(!names)FAIL("%s: lease-allow capabilities is a list of names",u->name);
			for(size_t j=0;names[j];j++){
				size_t k;
				for(k=0;k<sizeof(capability_names)/sizeof(*capability_names);k++)
					if(!strcmp(names[j],capability_names[k].name))break;
				if(k==sizeof(capability_names)/sizeof(*capability_names)){
					char unknown[64];
					strlcpy(unknown,names[j],sizeof(unknown));
					strv_free(names);
					FAIL("%s: lease-allow has no capability %s",u->name,unknown);
				}
				if(capability_names[k].number>=64){
					strv_free(names);
					FAIL("%s: lease-allow capability is out of range",u->name);
				}
				s->lease_capabilities|=UINT64_C(1)<<capability_names[k].number;
			}
			strv_free(names);
		}else FAIL("%s: lease-allow has no %s",u->name,c->keys[i]);
	}
	if(!declared)FAIL("%s: lease-allow must name a UID, group or capability",u->name);
	return 0;
}

static bool delegated_identifier(const char*name){
	if(!name||!*name||strlen(name)>=64)return false;
	for(const char*at=name;*at;at++)
		if(!((*at>='a'&&*at<='z')||(*at>='0'&&*at<='9')||*at=='-'||*at=='_'||*at=='.'))return false;
	return true;
}

bool delegated_display_identifier(const char*name){
	char*end;
	char canonical[24];
	unsigned long value;
	if(!name||!*name||strlen(name)>=sizeof(canonical)||*name<'0'||*name>'9')return false;
	errno=0;
	value=strtoul(name,&end,10);
	if(errno||*end||value>UINT_MAX||snprintf(canonical,sizeof(canonical),"%lu",value)<0)return false;
	return !strcmp(name,canonical);
}

static int delegated_capabilities(unit*u,const cfg*c,uint64_t*out,
	char*error,size_t len){
	char**names;
	*out=0;
	if(!c)return 0;
	if(!(names=cfg_strings(c)))FAIL("%s: delegated role capabilities is a list",u->name);
	for(size_t i=0;names[i];i++){
		size_t j;
		for(j=0;j<sizeof(capability_names)/sizeof(*capability_names);j++)
			if(!strcmp(names[i],capability_names[j].name))break;
		if(j==sizeof(capability_names)/sizeof(*capability_names)){
			char unknown[64];
			strlcpy(unknown,names[i],sizeof(unknown));
			strv_free(names);
			FAIL("%s: delegated role has no capability %s",u->name,unknown);
		}
		*out|=1ULL<<capability_names[j].number;
	}
	strv_free(names);
	return 0;
}

static int parse_delegated_roles(unit*u,service*s,const cfg*c,char*error,
	size_t len){
	if(!c||c->kind!=CFG_LIST||!c->count||c->count>32)
		FAIL("%s: delegated-roles is a nonempty list",u->name);
	s->delegated_roles=calloc(c->count,sizeof(*s->delegated_roles));
	if(!s->delegated_roles)return ENOMEM;
	s->delegated_role_count=c->count;
	for(size_t i=0;i<c->count;i++){
		const cfg*item=c->items[i];
		const char*name,*type,*path,*component,*user,*group;
		char**group_names;
		const cfg*groups_cfg;
		delegated_role*r=&s->delegated_roles[i];
		uid_t uid=0;
		gid_t gid=0;
		if(item->kind!=CFG_MAP)FAIL("%s: delegated role is a map",u->name);
		for(size_t j=0;j<item->count;j++)
			if(strcmp(item->keys[j],"name")&&strcmp(item->keys[j],"type")&&
				strcmp(item->keys[j],"executable")&&strcmp(item->keys[j],"component")&&
				strcmp(item->keys[j],"uid")&&strcmp(item->keys[j],"gid")&&
				strcmp(item->keys[j],"capabilities")&&strcmp(item->keys[j],"groups"))
				FAIL("%s: delegated role has no %s",u->name,item->keys[j]);
		name=cfg_str(cfg_get(item,"name"));
		type=cfg_str(cfg_get(item,"type"));
		path=cfg_str(cfg_get(item,"executable"));
		component=cfg_str(cfg_get(item,"component"));
		user=cfg_str(cfg_get(item,"uid"));
		group=cfg_str(cfg_get(item,"gid"));
		groups_cfg=cfg_get(item,"groups");
		if(!delegated_identifier(name)||!type||(!strcmp(type,"component")&&
			(!path||path[0]!='/'||!component||!delegated_identifier(component)||
			!user||!group))||(!strcmp(type,"app")&&
			(strcmp(name,"app")||!path||strcmp(path,"/bin/pkgd")||
			!component||strcmp(component,"apps"))))
			FAIL("%s: invalid delegated role",u->name);
		if(strcmp(type,"component")&&strcmp(type,"app"))
			FAIL("%s: delegated role type is component or app",u->name);
		if(!strcmp(type,"app")&&(user||group))
			FAIL("%s: app delegated role cannot set uid/gid",u->name);
		for(size_t j=0;j<i;j++)if(!strcmp(s->delegated_roles[j].name,name))
			FAIL("%s: duplicate delegated role %s",u->name,name);
		if(!(r->name=strdup(name))||!(r->path=strdup(path))||
			!(r->component=strdup(component)))return ENOMEM;
		r->app=!strcmp(type,"app");
		if(!r->app){
			if(lookup_user(user,&uid,NULL,NULL)||lookup_group(group,&gid)||!uid)
				FAIL("%s: delegated role %s needs a non-root uid/gid",u->name,name);
			r->uid=uid,r->gid=gid;
		}
		if(groups_cfg){
			if(r->app||!(group_names=cfg_strings(groups_cfg)))
				FAIL("%s: delegated role groups are for components",u->name);
			for(size_t j=0;group_names[j];j++){
				gid_t extra;
				if(j>=sizeof(r->groups)/sizeof(*r->groups) ||
					lookup_group(group_names[j],&extra)){
					strv_free(group_names);
					FAIL("%s: invalid delegated role group",u->name);
				}
				r->groups[r->group_count++]=extra;
			}
			strv_free(group_names);
		}
		if(delegated_capabilities(u,cfg_get(item,"capabilities"),
			&r->capabilities,error,len))return EINVAL;
		if(r->capabilities)
			FAIL("%s: delegated roles must not carry capabilities",u->name);
	}
	return 0;
}

static int service_parse(unit*u,const cfg*c,char*error,size_t len){
	service*s;
	const char*mode;
	int r;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a service needs a service: map",u->name);
	if(!(s=calloc(1,sizeof(*s))))return ENOMEM;
	u->data=s;
	s->stage=ST_NONE;
	s->ready_fd=s->log_write[0]=s->log_write[1]=-1;
	s->watchdog_fd=-1;
	s->stage_exec_fd=s->main_exec_fd=-1;
	s->main_status=-1;
	s->kill_timer.ctx=u;
	if(!(mode=cfg_str(cfg_get(c,"mode"))))FAIL("%s: a service needs a mode",u->name);
	if(!strcmp(mode,"once"))s->mode=MODE_ONCE;
	else if(!strcmp(mode,"daemon"))s->mode=MODE_DAEMON;
	else if(!strcmp(mode,"foreground"))s->mode=MODE_FOREGROUND;
	else FAIL("%s: mode %s is none of once, daemon or foreground",u->name,mode);
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*v=c->items[i];
		if(!strcmp(key,"mode"))continue;
		if(!strcmp(key,"startup-pipe")){
			if(!cfg_bool(v,&s->startup_pipe))FAIL("%s: startup-pipe is true or false",u->name);
		}else if(!strcmp(key,"watchdog")){
			if(!cfg_seconds(v,&s->watchdog)||(s->watchdog&&s->watchdog<100))
				FAIL("%s: watchdog is zero or at least 0.1 seconds",u->name);
		}else if(!strcmp(key,"console")){
			const char*con=cfg_str(v);
			if(v->kind==CFG_NULL||(con&&!strcmp(con,"null")))s->console=CON_NULL;
			else if(con&&!strcmp(con,"log"))s->console=CON_LOG;
			else if(con&&!strcmp(con,"path"))s->console=CON_PATH;
			else if(con&&con[0]=='/'){
				s->console=CON_PATH;
				if(!(s->console_path=strdup(con)))return ENOMEM;
			}else FAIL("%s: console is null, log, path or a path",u->name);
		}else if(!strcmp(key,"environs")){
			if(v->kind!=CFG_MAP)FAIL("%s: environs is a map",u->name);
			if(!(s->environ=calloc(1,sizeof(char*))))return ENOMEM;
			for(size_t j=0;j<v->count;j++){
				if(!cfg_str(v->items[j])||!*v->keys[j]||strchr(v->keys[j],'='))FAIL("%s: environ %s is not a value",u->name,v->keys[j]);
				if(!(s->environ=strv_add_pair(s->environ,v->keys[j],cfg_str(v->items[j]))))return ENOMEM;
			}
		}else if(!strcmp(key,"working-directory")){
			if(!cfg_str(v)||cfg_str(v)[0]!='/'||!(s->workdir=strdup(cfg_str(v))))FAIL("%s: working-directory is a path",u->name);
		}else if(!strcmp(key,"umask")){
			char*end;
			const char*m=cfg_str(v);
			unsigned long mask=m?strtoul(m,&end,8):0;
			if(!m||*end||mask>0777)FAIL("%s: umask is octal",u->name);
			s->umask=(mode_t)mask;
			s->has_umask=true;
		}else if(!strcmp(key,"no-new-privileges")){
			if(!cfg_bool(v,&s->no_new_privs))FAIL("%s: no-new-privileges is true or false",u->name);
			s->has_no_new_privs = true;
		} else if (!strcmp(key, "test-fail") &&
			   (test_boot || test_mode)) {
			const char *step = cfg_str(v);

			if (step && !strcmp(step, "cgroup"))
				s->test_fail = FAIL_CGROUP;
			else if (step && !strcmp(step, "cgroup-create"))
				s->test_fail = FAIL_CGROUP_CREATE;
			else if (step && !strcmp(step, "capabilities"))
				s->test_fail = FAIL_CAPABILITIES;
			else if (step && !strcmp(step, "securebits"))
				s->test_fail = FAIL_SECUREBITS;
			else if (step && !strcmp(step, "no-new-privileges"))
				s->test_fail = FAIL_NO_NEW_PRIVS;
			else if (step && !strcmp(step, "uid-identity"))
				s->test_fail = FAIL_UID_IDENTITY;
			else if (step && !strcmp(step, "gid-identity"))
				s->test_fail = FAIL_GID_IDENTITY;
			else if (step && !strcmp(step, "ready-watch"))
				s->test_fail = FAIL_READY_WATCH;
			else
				FAIL("%s: unknown test-fail step", u->name);
		} else if (!strcmp(key, "capabilities")) {
			if((r=parse_capabilities(u,&s->capabilities,v,error,len)))return r;
			s->has_capabilities=true;
		} else if(!strcmp(key,"delegated-roles")){
			if((r=parse_delegated_roles(u,s,v,error,len)))return r;
		} else if (!strcmp(key, "capability-bounding-set")) {
			if((r=parse_capabilities(u,&s->bounding,v,error,len)))return r;
			s->has_bounding=true;
		} else if (!strcmp(key, "limits")) {
			if((r=parse_limits(u,s,v,error,len)))return r;
		} else if (!strcmp(key, "bus-activate")) {
			if(!(s->bus_activate=cfg_strings(v)))FAIL("%s: bus-activate is a list of IPCBUS paths",u->name);
		} else if (!strcmp(key, "bus-prefix")) {
			if(!(s->bus_prefix=cfg_strings(v)))FAIL("%s: bus-prefix is a list of IPCBUS paths",u->name);
		} else if (!strcmp(key, "bus-group")) {
			if(!cfg_str(v)||!(s->bus_group=strdup(cfg_str(v))))FAIL("%s: bus-group is a group",u->name);
		} else if (!strcmp(key, "session-scopes")) {
			if(!cfg_bool(v,&s->session_scopes))FAIL("%s: session-scopes is true or false",u->name);
		}else if(!strcmp(key,"bus-own")){
			if(!(s->bus_own=cfg_strings(v))||!s->bus_own[0])FAIL("%s: bus-own is a nonempty path list",u->name);
		}else if(!strcmp(key,"bus-lease")){
			if(!cfg_bool(v,&s->bus_lease))FAIL("%s: bus-lease is true or false",u->name);
		} else if (!strcmp(key, "lease-idle")) {
			if (!cfg_seconds(v, &s->lease_idle))
				FAIL("%s: lease-idle is seconds", u->name);
			s->lease_managed = true;
		} else if (!strcmp(key, "lease-allow")) {
			if((r=parse_lease_allow(u,s,v,error,len)))return r;
		} else if (!strcmp(key, "security")) {
			const char *role;
			const cfg *domain_cfg = cfg_get(v, "domain");
			const cfg *role_cfg = cfg_get(v, "role");
			char **grants;
			const cfg *grants_cfg = cfg_get(v, "grants");

			if (v->kind != CFG_MAP)
				FAIL("%s: security is a map", u->name);
			role = cfg_str(role_cfg);
			if ((role_cfg && (!role || (strcmp(role, "none") && strcmp(role, "service")))) ||
			    (role && !strcmp(role, "service") && !service_role_path_valid(u->source, u->name)) ||
			    (!role && !domain_cfg))
				FAIL("%s: security role %s needs a trusted unit at %s", u->name,
					role ?: "(missing)", u->source ?: "(none)");
			s->role_service = role && !strcmp(role, "service");
			s->role_none = role && !strcmp(role, "none");
			if (domain_cfg) {
				const char *domain = cfg_str(domain_cfg);
				size_t n = domain ? strlen(domain) : 0;
				if (!service_role_path_valid(u->source, u->name))
					FAIL("%s: security domain needs a trusted unit", u->name);
				if (n < 3 || n >= sizeof(s->domain) || strcmp(domain + n - 2, "_t") ||
				    domain[0] < 'a' || domain[0] > 'z' ||
				    strspn(domain, "abcdefghijklmnopqrstuvwxyz0123456789_") != n)
					FAIL("%s: invalid security domain", u->name);
				memcpy(s->domain, domain, n + 1);
			}
			if (grants_cfg) {
				size_t grant_count = 0;

				grants = cfg_strings(grants_cfg);
				if (!grants || !grants[0]) {
					strv_free(grants);
					FAIL("%s: security grants is nonempty", u->name);
				}
				for (size_t i = 0; grants[i]; i++) {
					if (++grant_count > 2) {
						strv_free(grants);
						FAIL("%s: too many security grants", u->name);
					}
					if (!strcmp(grants[i], "admin"))
						s->grants_admin = true;
					else if (!strcmp(grants[i], "accessibility"))
						s->grants_accessibility = true;
					else if (!strcmp(grants[i], "app-events"))
						s->grants_app_events = true;
					else {
						strv_free(grants);
						FAIL("%s: unknown security grant", u->name);
					}
				}
				strv_free(grants);
			}
		}else if(!strcmp(key,"actions")){
			if(v->kind!=CFG_MAP)FAIL("%s: actions is a map",u->name);
			for(size_t j=0;j<v->count;j++){
				int st;
				for(st=0;st<ST_COUNT;st++)if(!strcmp(stage_names[st],v->keys[j]))break;
				if(st==ST_COUNT)FAIL("%s: there is no action %s",u->name,v->keys[j]);
				if((r=parse_action(u,v->items[j],&s->actions[st],error,len)))return r;
			}
		} else
			FAIL("%s: a service has no %s", u->name, key);
	}
	if(!s->actions[ST_START])FAIL("%s: a service needs a start action",u->name);
	for(int st=0;st<ST_COUNT;st++){
		svc_action*a=s->actions[st];
		uid_t uid=0,r;
		bool root;
		if(!a)continue;
		if(s->role_service&&!a->user)
			FAIL("%s: %s action must declare user",u->name,stage_names[st]);
		if(a->user&&(r=lookup_user(a->user,&uid,NULL,NULL)))FAIL("%s: %s",u->name,strerror(r));
		root=!a->user||!uid;
		if(!root&&s->has_no_new_privs&&!s->no_new_privs)
			FAIL("%s: no-new-privileges must be true for a non-root unit",u->name);
		if(s->has_capabilities&&s->capabilities&&root)
			FAIL("%s: capabilities need a non-root user",u->name);
	}
	if(s->has_bounding&&(s->capabilities&~s->bounding))
		FAIL("%s: capabilities exceed the bounding set",u->name);
	if(s->bus_own&&!s->role_service)FAIL("%s: bus-own requires a trusted service role",u->name);
	if(s->bus_prefix&&!s->role_service)FAIL("%s: bus-prefix requires a trusted service role",u->name);
	if(s->bus_lease&&(!s->role_service||!s->bus_own))FAIL("%s: bus-lease requires a service-owned path",u->name);
	if (s->lease_managed && (!s->bus_own || s->bus_lease || s->mode == MODE_ONCE))
		FAIL("%s: lease-idle requires an unbound long-running service", u->name);
	if (s->lease_managed)
		for (size_t index = 0; s->bus_own[index]; index++) {
			const char *path = s->bus_own[index];
			if (strncmp(path, "/apps/", 6) || !path[6] || strchr(path + 6, '/'))
				FAIL("%s: lease-idle requires /apps/<package> paths", u->name);
		}
	if((s->lease_uid_count||s->lease_gid_count||s->lease_capabilities)&&!s->lease_managed)
		FAIL("%s: lease-allow requires lease-idle",u->name);
	if(s->console==CON_PATH&&!s->console_path&&!(s->console_path=strdup("/dev/console")))return ENOMEM;
	return 0;
}

char**service_bus_prefixes(unit*u){
	return u->type==UNIT_SERVICE&&SVC(u)?SVC(u)->bus_activate:NULL;
}

/*
 * Whose the prefixes are: the account the start action runs as. A unit
 * that names no user runs as root; one whose account cannot be resolved
 * runs as no one, which the start itself reports, so its prefixes stay
 * root's alone rather than opening them to whoever would have run it.
 * The group is the one the action names: its primary group is shared
 * with every other account that has it, and a rule over a group lets
 * all of them in. A unit whose own group is one that others hold names
 * the group of its prefixes with bus-group; one that names no group
 * there is left to root, never to the group it runs as.
 */
int service_bus_account(unit*u,uid_t*uid,gid_t*gid){
	svc_action*a;
	const char*group;
	gid_t primary;
	int e;
	*uid=0;
	*gid=-1;
	if(u->type!=UNIT_SERVICE||!SVC(u)||!(a=SVC(u)->actions[ST_START]))return 0;
	if(a->user&&(e=lookup_user(a->user,uid,&primary,NULL)))return e;
	group=SVC(u)->bus_group?:a->group;
	if(group&&(e=lookup_group(group,gid))){
		if(SVC(u)->bus_group)
			mgr_log(LOG_ERR,"%s: bus-group %s: %s; its bus prefixes stay root's",u->name,group,strerror(e));
		return e;
	}
	return 0;
}

char**service_bus_declared(unit*u){
	return u->type==UNIT_SERVICE&&SVC(u)?SVC(u)->bus_prefix:NULL;
}

char**service_bus_owned(unit*target){
	return target->type==UNIT_SERVICE&&SVC(target)?SVC(target)->bus_own:NULL;
}

bool service_lease_idle(unit *target, uint64_t *idle)
{
	service *state = target->type == UNIT_SERVICE ? SVC(target) : NULL;
	if (!state || !state->lease_managed)
		return false;
	if (idle)
		*idle = state->lease_idle;
	return true;
}

bool service_lease_authorized(unit*target,const ipcbus_message*msg){
	service*state=target&&target->type==UNIT_SERVICE?SVC(target):NULL;
	if(!state||!state->lease_managed||!msg)return false;
	if(service_lease_role_default_allowed(msg))return true;
	for(size_t i=0;i<state->lease_uid_count;i++)
		if(msg->uid==state->lease_uids[i])return true;
	for(size_t i=0;i<state->lease_gid_count;i++)
		if(ipcbus_peer_in_group(msg,state->lease_gids[i]))return true;
	for(unsigned cap=0;cap<64;cap++)
		if((state->lease_capabilities&(UINT64_C(1)<<cap))&&ipcbus_peer_capable(msg,cap))return true;
	return false;
}

bool service_lease_watch_authorized(const ipcbus_message*msg){
	if(!msg)return false;
	if(!msg->uid)return true;
	for(list*l=units.head;l;l=list_next(l)){
		unit*target=container_of(l,unit,node);
		if(service_lease_authorized(target,msg))return true;
	}
	return false;
}

int service_start_bound(unit*target,uint64_t lease_bus){
	service*state=target->type==UNIT_SERVICE?SVC(target):NULL;
	int result=EINVAL;
	if(!state||!state->bus_lease||!lease_bus)return EINVAL;
	if(!bus_client_watched(lease_bus))return EACCES;
	if(!unit_inactive(target)||state->lease_bus)return EBUSY;
	service_test_before_start_bound(lease_bus);
	if(!bus_client_watched(lease_bus))return EACCES;
	state->lease_bus=lease_bus;
	state->client_bus=lease_bus;
	result=unit_start(target);
	if(result)state->lease_bus=state->client_bus=0;
	return result;
}

/*
 * A test-only interleave point: the manager waits here for the test to
 * destroy the client before it starts the bound unit. It is never armed
 * outside a test boot.
 */
void service_test_before_start_bound(uint64_t lease_bus){
	uint64_t deadline;
	int fd,ack;
	if(!test_boot&&!test_mode)return;
	if(lifetime_hook_done)return;
	deadline=now_ms()+5000;
	do{
		if((fd=open(LIFETIME_READY,O_RDONLY|O_CLOEXEC))>=0){
			close(fd);
			ack=open(LIFETIME_ACK,O_CREAT|O_WRONLY|O_TRUNC|O_CLOEXEC,0600);
			if(ack>=0)close(ack);
			lifetime_hook_done=true;
			break;
		}
		if(errno!=ENOENT||now_ms()>=deadline){
			lifetime_hook_done=true;
			return;
		}
		usleep(1000);
	}while(1);
	deadline=now_ms()+5000;
	do{
		if((fd=open(LIFETIME_GO,O_RDONLY|O_CLOEXEC))>=0){
			close(fd);
			bus_test_client_gone(lease_bus);
			return;
		}
		if(errno!=ENOENT||now_ms()>=deadline)return;
		usleep(1000);
	}while(1);
}

/* A watched client connection closed: stop every unit it still keeps bound. */
void service_client_died(uint64_t bus){
	for(;;){
		unit*found=NULL;
		for(list*l=units.head;l;l=list_next(l)){
			unit*u=container_of(l,unit,node);
			service*s=u->type==UNIT_SERVICE?SVC(u):NULL;
			if(s&&s->client_bus==bus){found=u;break;}
		}
		if(!found)return;
		SVC(found)->client_bus=0;
		(void)unit_stop(found);
	}
}

int service_exit_code(unit*u){
	int status;
	if(u->type!=UNIT_SERVICE||!SVC(u)||(status=SVC(u)->main_status)<0)return -1;
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return -1;
}

// The cgroup of a process as /proc/<pid>/cgroup names it, once, not every service.
static int process_cgroup(pid_t pid,char*buf,size_t len){
	char path[64],*line,*end,*name;
	ssize_t n;
	int fd;
	if(snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid)>=(int)sizeof(path))return ERANGE;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return errno;
	n=read(fd,buf,len-1);
	close(fd);
	if(n<0)return errno;
	buf[n]=0;
	line=strstr(buf,"\n0::");
	line=line?line+1:strncmp(buf,"0::",3)?NULL:buf;
	if(!line||!line[3])return EPROTO;
	name=line+3;
	if(*name!='/')return EPROTO;
	if((end=strpbrk(name,"\r\n"))) *end=0;
	if(name!=buf)memmove(buf,name,strlen(name)+1);
	return 0;
}

// Which service owns a process, as the cgroup every process of it joins before exec.
int service_cgroup_of_pid(pid_t pid,char*out,size_t len){
	static const char root[]="/sys/fs/cgroup";
	char where[512];
	int r;
	if(pid<=0||!out||!len)return EINVAL;
	out[0]=0;
	if((r=process_cgroup(pid,where,sizeof(where))))return r;
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		service*s;
		const char*path;
		if(u->type!=UNIT_SERVICE||(u->status!=STAT_STARTING&&!unit_active(u))||
		   !(s=SVC(u))||!s->cg)continue;
		path=cgroup_path(s->cg);
		if(!path||strncmp(path,root,sizeof(root)-1))continue;
		if(strcmp(path+sizeof(root)-1,where))continue;
		if((size_t)snprintf(out,len,"%s",path)>=len){
			out[0]=0;
			return ENAMETOOLONG;
		}
		return 0;
	}
	return ESRCH;
}

bool service_session_scopes(const char*path){
	if(!path)return false;
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		service*s;
		/* A service still starting has its cgroup, and may already have children. */
		if(u->type!=UNIT_SERVICE||(u->status!=STAT_STARTING&&!unit_active(u))||
		   !(s=SVC(u))||!s->cg||!s->session_scopes)continue;
		if(!strcmp(cgroup_path(s->cg),path))return true;
	}
	return false;
}

/* -------------------------------------------------------------- processes */

// the environment a process of u starts with
static char**environment(unit*u,service*s,const char*home,const char*user,int nfds,
	int startup_fd,int watchdog_fd){
	char entry[64];
	char**env=calloc(1,sizeof(char*));
	for(size_t i=0;env&&base_environ&&base_environ[i];i++)
		if(strncmp(base_environ[i],"HOME=",5)&&strncmp(base_environ[i],"USER=",5))env=strv_add(env,base_environ[i]);
	for(size_t i=0;env&&s->environ&&s->environ[i];i++)env=strv_add(env,s->environ[i]);
	// names and paths whole, however long; only the numbers below have a size known
	if(env)env=strv_add_pair(env,"ESYSMGR_UNIT",u->name);
	if(env&&home)env=strv_add_pair(env,"HOME",home);
	if(env&&user)env=strv_add_pair(env,"USER",user);
	int sockets=nfds-(s->bus_own&&nfds?1:0);
	if(env&&sockets){
		snprintf(entry,sizeof(entry),"ESYSMGR_LISTEN_FDS=%d",sockets);
		env=strv_add(env,entry);
		if(env)env=strv_add(env,"ESYSMGR_LISTEN_FD_START=3");
	}
	if(env&&nfds&&s->bus_own){
		snprintf(entry,sizeof(entry),"ESYSMGR_BUS_FD=%d",3+nfds-1);
		env=strv_add(env,entry);
	}
	if(env&&startup_fd>=0){
		snprintf(entry,sizeof(entry),"ESYSMGR_STARTUP_FD=%d",startup_fd);
		env=strv_add(env,entry);
	}
	if(env&&watchdog_fd>=0){
		snprintf(entry,sizeof(entry),"ESYSMGR_WATCHDOG_FD=%d",watchdog_fd);
		env=strv_add(env,entry);
		if(env){
			snprintf(entry,sizeof(entry),"ESYSMGR_WATCHDOG_MS=%llu",
				(unsigned long long)s->watchdog);
			env=strv_add(env,entry);
		}
	}
	return env;
}

static void exec_path(char*const argv[],char*const envp[]){
	static const char*const dirs[]={"/bin","/sbin","/usr/bin","/usr/sbin"};
	char path[512];
	if(strchr(argv[0],'/')){
		execve(argv[0],argv,envp);
		return;
	}
	for(size_t i=0;i<sizeof(dirs)/sizeof(*dirs);i++){
		snprintf(path,sizeof(path),"%s/%s",dirs[i],argv[0]);
		execve(path,argv,envp);
	}
}

static int apply_no_new_privs(service *s, bool nonroot)
{
	if (s->test_fail == FAIL_NO_NEW_PRIVS)
		return -EPERM;
	if (!(s->has_no_new_privs ? s->no_new_privs : nonroot))
		return 0;
	return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0 ? -errno : 0;
}

static int apply_securebits(service *s)
{
	if (s->test_fail == FAIL_SECUREBITS)
		return -EPERM;
	return prctl(PR_SET_SECUREBITS, SERVICE_SECUREBITS, 0, 0, 0) < 0 ? -errno
									: 0;
}

/*
 * Only the capabilities a unit declares may survive exec.  The bounding
 * set is lowered while the manager's child is still root, and a request
 * for anything already outside it fails before the program runs.
 */
static int prepare_capabilities(service *s, uint64_t capabilities)
{
	if (s->test_fail == FAIL_CAPABILITIES)
		return -EPERM;
	for (unsigned int cap = 0; cap < 64; cap++) {
		uint64_t mask = 1ULL << cap;
		int present = prctl(PR_CAPBSET_READ, cap, 0, 0, 0);

		if (present < 0) {
			if (errno == EINVAL && !(capabilities >> cap))
				return 0;
			return -errno;
		}
		if (capabilities & mask) {
			if (!present)
				return -EPERM;
			continue;
		}
		if (prctl(PR_CAPBSET_DROP, cap, 0, 0, 0) < 0)
			return -errno;
	}
	return 0;
}

static int apply_capabilities(uint64_t capabilities)
{
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct caps[2]={{0}};
	caps[0].permitted = (uint32_t)capabilities;
	caps[0].effective = (uint32_t)capabilities;
	caps[0].inheritable = (uint32_t)capabilities;
	caps[1].permitted = (uint32_t)(capabilities >> 32);
	caps[1].effective = (uint32_t)(capabilities >> 32);
	caps[1].inheritable = (uint32_t)(capabilities >> 32);
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) < 0)
		return -errno;
	if (capset(&header, caps) < 0)
		return -errno;
	for (unsigned int cap = 0; cap < 64; cap++) {
		if (!(capabilities & (1ULL << cap)))
			continue;
		if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, cap, 0, 0) < 0)
			return -errno;
	}
	return 0;
}

static int limit_root_caps(uint64_t bound)
{
	struct __user_cap_header_struct header = {
		.version = _LINUX_CAPABILITY_VERSION_3,
	};
	struct __user_cap_data_struct caps[2];
	if (capget(&header, caps) < 0)
		return errno;
	for (unsigned i = 0; i < 2; i++) {
		uint32_t mask = (uint32_t)(bound >> (32 * i));
		caps[i].permitted &= mask;
		caps[i].effective &= mask;
		caps[i].inheritable &= mask;
	}
	return capset(&header, caps) < 0 ? errno : 0;
}

// in the child: become what the action says and run it; on failure the errno goes to err
static void child_run(unit*u,service*s,svc_action*a,int err,int*fds,int nfds,
	int startup_fd,int watchdog_fd){
	char procs[600],*home=NULL;
	char**env;
	const char*user=a->user;
	uid_t uid=0,ruid,euid,suid;
	gid_t gid=0,groups[32],rgid,egid,sgid;
	size_t ngroups=0;
	sigset_t none;
	bool nonroot;
	int fd,e=0;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK,&none,NULL);
	for(int sig=1;sig<32;sig++)if(sig!=SIGKILL&&sig!=SIGSTOP)signal(sig,SIG_DFL);
	// into the service's group before anything can fork away from it
	if(s->cg){
		snprintf(procs,sizeof(procs),"%s/cgroup.procs",cgroup_path(s->cg));
		if(s->test_fail==FAIL_CGROUP)e=EPERM;
		else e=write_text(procs,"0");
		if(e)goto fail;
	}
	setsid();
	if(user&&(e=lookup_user(user,&uid,&gid,&home)))goto fail;
	if(a->group&&(e=lookup_group(a->group,&gid)))goto fail;
	nonroot = user && uid != 0;
	if(nonroot&&s->has_no_new_privs&&!s->no_new_privs){
		e=EPERM;
		goto fail;
	}
	if(!nonroot&&s->has_capabilities&&s->capabilities){
		e=EPERM;
		goto fail;
	}
	/*
	 * The descriptors it is given, at 3 and on, the startup pipe after
	 * them: what is to be kept moves above all of those places first, so
	 * putting one in its place overwrites nothing still needed, and every
	 * one is put there, which also clears its close-on-exec.
	 */
	{
		int base=3+nfds+2;
		if((fd=fcntl(err,F_DUPFD_CLOEXEC,base))<0){
			e=errno;
			goto fail;
		}
		err=fd;
		for(int i=0;i<nfds;i++)if((fds[i]=fcntl(fds[i],F_DUPFD_CLOEXEC,base))<0){
			e=errno;
			goto fail;
		}
		if(startup_fd>=0&&(startup_fd=fcntl(startup_fd,F_DUPFD_CLOEXEC,base))<0){
			e=errno;
			goto fail;
		}
		if(watchdog_fd>=0&&(watchdog_fd=fcntl(watchdog_fd,F_DUPFD_CLOEXEC,base))<0){
			e=errno;
			goto fail;
		}
		for(unsigned i=0;i<2;i++)if(s->console==CON_LOG&&s->log_write[i]>=0&&
			(s->log_write[i]=fcntl(s->log_write[i],F_DUPFD_CLOEXEC,base))<0){
			e=errno;
			goto fail;
		}
	}
	for(int i=0;i<nfds;i++)if(dup2(fds[i],3+i)<0){
		e=errno;
		goto fail;
	}
	bool publication=a==s->actions[ST_START]&&s->bus_own&&nfds;
	if(publication&&fcntl(3+nfds-1,F_SETFD,FD_CLOEXEC)<0){e=errno;goto fail;}
	if(startup_fd>=0){
		if(dup2(startup_fd,3+nfds)<0){
			e=errno;
			goto fail;
		}
		startup_fd=3+nfds;
	}
	if(watchdog_fd>=0){
		if(dup2(watchdog_fd,3+nfds+1)<0){
			e=errno;
			goto fail;
		}
		watchdog_fd=3+nfds+1;
	}
	fd=open(s->console==CON_PATH?s->console_path:"/dev/null",O_RDWR|O_NOCTTY|O_CLOEXEC);
	if(fd<0){
		e=errno;
		goto fail;
	}
	dup2(fd,0);
	if(s->console==CON_LOG&&s->log_write[0]>=0&&s->log_write[1]>=0){
		dup2(s->log_write[0],1);
		dup2(s->log_write[1],2);
	}else{
		dup2(fd,1);
		dup2(fd,2);
	}
	// nothing else of ours goes along, but err, which exec closes
	{
		struct rlimit nofile;
		int top=getrlimit(RLIMIT_NOFILE,&nofile)==0&&nofile.rlim_cur<=65536?(int)nofile.rlim_cur:65536;
		int first=3+nfds+(startup_fd>=0);
		for(int i=first;i<top;i++)
			if(i!=err&&i!=watchdog_fd)close(i);
	}
	if(s->has_umask)umask(s->umask);
	for(size_t i=0;i<s->nlimits;i++)if(setrlimit(s->limits[i].resource,&s->limits[i].limit)<0){
		e=errno;
		goto fail;
	}
	e = apply_no_new_privs(s, nonroot);
	if (e) {
		e = -e;
		goto fail;
	}
	if (nonroot) {
		e = apply_securebits(s);
		if (e) {
			e = -e;
			goto fail;
		}
	}
	if(chdir(s->workdir?:home?:"/")<0&&chdir("/")<0){
		e=errno;
		goto fail;
	}
	if (nonroot || s->has_bounding) {
		e = prepare_capabilities(s, nonroot ? s->capabilities : s->bounding);
		if (e) {
			e = -e;
			goto fail;
		}
	}
	if(user||a->group){
		if (nonroot && s->capabilities &&
		    prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0) {
			e=errno;
			goto fail;
		}
		if(user&&(e=user_groups(user,gid,groups,32,&ngroups)))goto fail;
		if(setgroups(ngroups,groups)<0||setresgid(gid,gid,gid)<0||(user&&setresuid(uid,uid,uid)<0)){
			e=errno;
			goto fail;
		}
	}
	if (nonroot) {
		e = apply_capabilities(s->capabilities);
		if (e) {
			e = -e;
			goto fail;
		}
	}
	if(!nonroot&&s->has_bounding&&(e=limit_root_caps(s->bounding)))goto fail;
	if(publication){
		int slot=3+nfds-1;
		/* Create the pool with the final credentials, before the trusted exec. */
		int recipient=ipcbus_sys_create(IPCBUS_CLOEXEC,0);
		if(recipient<0){e=errno;goto fail;}
		if((e=bus_bind_unit(u,slot,recipient,s->lease_bus)))goto fail;
		if(dup2(recipient,slot)<0){e=errno;goto fail;}
		close(recipient);
	}
	if(!(env=environment(u,s,home,user,nfds,startup_fd,watchdog_fd))){
		e=ENOMEM;
		goto fail;
	}
	if (s->role_service) {
		unsigned long role_grants = s->grants_admin ? PR_AUX_GRANT_ADMIN : 0;

		if (s->grants_app_events)
			role_grants |= PR_AUX_GRANT_APP_EVENTS;
		if (prctl(PR_AUX_SET_EXEC_ROLE, AUX_ROLE_SERVICE, u->name,
			role_grants | (s->grants_accessibility ?
			PR_AUX_GRANT_ACCESSIBILITY : 0), 0) < 0) {
			e = errno;
			goto fail;
		}
	}
	if(s->test_fail==FAIL_UID_IDENTITY)uid++;
	if(s->test_fail==FAIL_GID_IDENTITY)gid++;
	if(getresuid(&ruid,&euid,&suid)<0||getresgid(&rgid,&egid,&sgid)<0){
		e=errno;
		goto fail;
	}
	if(ruid!=uid||euid!=uid||suid!=uid||rgid!=gid||egid!=gid||sgid!=gid||
	   nonroot!=(euid!=0)){
		e=EPERM;
		goto fail;
	}
	if(nonroot&&s->has_no_new_privs&&!s->no_new_privs){
		e=EPERM;
		goto fail;
	}
	if(!nonroot&&s->has_capabilities&&s->capabilities){
		e=EPERM;
		goto fail;
	}
	if(a==s->actions[ST_START]&&s->domain[0]){
		char context[AUXMAC_CONTEXT_MAX];
		snprintf(context,sizeof(context),"system_u:system_r:%s:s0",s->domain);
		e=auxmac_set_context(LSM_ATTR_EXEC,context);
		if(e)goto fail;
	}
	exec_path(a->argv,env);
	e=errno;
	fail:
	(void)write(err,&e,sizeof(e));
	_exit(127);
}

static void on_child(void*ctx,pid_t pid,int status);

/*
 * What the sockets for u hand it: everything the running ones listen on,
 * then a connection one of them accepted, which is the caller's to close.
 */
static int socket_handover(unit*u,int**out,int*count,int*conn){
	size_t n=0,cap=0;
	int*fds=NULL;
	*conn=-1;
	for(list*l=units.head;l;l=list_next(l)){
		unit*o=container_of(l,unit,node);
		const char*target=socket_target(o);
		size_t have;
		if(!target||strcmp(target,u->name)||!(have=socket_fds(o,NULL,0)))continue;
		// with room kept for a connection after them
		if(have+1>cap-n){
			int*more=realloc(fds,(n+have+1)*sizeof(*fds));
			if(!more){
				free(fds);
				return ENOMEM;
			}
			fds=more;
			cap=n+have+1;
		}
		n+=socket_fds(o,fds+n,cap-n);
	}
	// the room for it is there already
	for(list*l=units.head;l&&*conn<0;l=list_next(l)){
		unit*o=container_of(l,unit,node);
		const char*target=socket_target(o);
		if(target&&!strcmp(target,u->name))*conn=socket_take_connection(o);
	}
	if(*conn>=0){
		if(!fds&&!(fds=malloc(sizeof(*fds)))){
			close(*conn);
			*conn=-1;
			return ENOMEM;
		}
		fds[n++]=*conn;
	}
	*out=fds;
	*count=(int)n;
	return 0;
}

/*
 * What the child says when it could not exec: the errno it wrote, 0 when it
 * did exec. The pipe ends at the exec, so a short wait tells it at once; a
 * child that does not get that far is heard of when it has ended.
 */
static int exec_outcome(int fd){
	struct pollfd p={.fd=fd,.events=POLLIN|POLLHUP};
	int e=0;
	ssize_t n;
	for(;;){
		int r=poll(&p,1,EXEC_WAIT_MS);
		if(r<0&&errno==EINTR)continue;
		if(r<=0)return -ETIMEDOUT;
		break;
	}
	do n=read(fd,&e,sizeof(e));while(n<0&&errno==EINTR);
	if(n!=(ssize_t)sizeof(e))e=0;
	return e;
}

typedef struct delegated_process{
	list node;
	uint64_t handle;
	pid_t pid;
	cgroup_watch*cg;
	bool listed;
	bool leader_reaped;
	bool empty;
	int status;
	/* Which display's app or window manager this is; other components are neither. */
	char display[24];
	bool app;
	bool manager;
	bool paused;
	/* The process the pause named, which may be gone before its resume. */
	pid_t paused_pid;
	uint64_t paused_start;
	/* The root manager that asked for the pause, watched until it ends. */
	watch*pauser;
	int pauser_fd;
}delegated_process;

static list_queue delegated_processes=list_queue_initiator;
static uint64_t delegated_next_handle;

static const delegated_role*delegated_role_find(const char*name){
	unit*u=unit_find("desktop-session");
	service*s=u&&u->type==UNIT_SERVICE?SVC(u):NULL;
	for(size_t index=0;s&&index<s->delegated_role_count;index++)
		if(!strcmp(s->delegated_roles[index].name,name))return &s->delegated_roles[index];
	return NULL;
}

static int delegated_drop_bounding(void){
	for(unsigned cap=0;cap<64;cap++)
		if(prctl(PR_CAPBSET_DROP,cap,0,0,0)<0&&errno!=EINVAL)return errno;
	return 0;
}

static uint64_t delegated_handle(void){
	if(++delegated_next_handle)return delegated_next_handle;
	return ++delegated_next_handle;
}

static void delegated_unbind(delegated_process*process){
	if(!process->pauser)return;
	unwatch(process->pauser);
	close(process->pauser_fd);
	process->pauser=NULL;
}

static void delegated_pauser_ended(void*ctx,uint32_t events){
	delegated_process*process=ctx;
	(void)events;
	delegated_unbind(process);
	if(process->paused&&!cgroup_signal(process->cg,SIGCONT))process->paused=false;
}

/* A root manager is no child of this process: its pidfd says when it ended. */
static int delegated_bind(delegated_process*process,pid_t caller){
	watch*ended;
	int fd=pidfd_open(caller,0);
	if(fd<0)return errno;
	if(!(ended=watch_fd(fd,EPOLLIN,delegated_pauser_ended,process))){
		close(fd);
		return ENOMEM;
	}
	delegated_unbind(process);
	process->pauser=ended,process->pauser_fd=fd;
	return 0;
}

static void delegated_finish(delegated_process*process){
	if(!process||!process->listed)return;
	delegated_unbind(process);
	process->listed=false;
	bus_delegated_changed(process->handle,process->pid,process->status);
	list_queue_remove(&delegated_processes,&process->node);
	cgroup_close(process->cg);
	free(process);
}

static void delegated_empty(void*ctx){
	delegated_process*process=ctx;
	process->empty=true;
	if(process->listed&&process->leader_reaped)delegated_finish(process);
}

static void delegated_publish_app(delegated_process*process){
	process->listed=true;
	list_queue_push(&delegated_processes,&process->node);
	/* The app may have exited before pkgd returned the attach result. */
	if(!cgroup_populated(process->cg))delegated_finish(process);
}

/* The pauses are kept here, so they end with the manager that asked for them. */
static void delegated_resume(const char*display){
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(!process->paused||strcmp(process->display,display))continue;
		int error=cgroup_signal(process->cg,SIGCONT);
		if(error)mgr_log(LOG_ERR,"resume %s: %s",cgroup_path(process->cg),strerror(error));
		else process->paused=false;
	}
}

static void delegated_child_reaped(void*ctx,pid_t pid,int status){
	delegated_process*process=ctx;
	(void)pid;
	process->status=status;
	process->leader_reaped=true;
	if(process->manager)delegated_resume(process->display);
	/* What an app's leader leaves behind must not stay stopped. */
	if(process->paused&&!cgroup_signal(process->cg,SIGCONT))process->paused=false;
	if(process->listed&&(process->empty||!cgroup_populated(process->cg)))delegated_finish(process);
}

static void delegated_stop_all(void){
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		(void)cgroup_kill_all(process->cg);
	}
}

static bool delegated_path_busy(const char*group){
	char path[600];
	if((size_t)snprintf(path,sizeof(path),"%s/%s",ESYSMGR_CGROUP,group)>=sizeof(path))return true;
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(!strcmp(cgroup_path(process->cg),path))return true;
	}
	return false;
}

/* The process --session-pid may name: the unit's own. */
static pid_t delegated_session_pid(void){
	unit*u=unit_find("desktop-session");
	return u&&u->type==UNIT_SERVICE?SVC(u)->main_pid:0;
}

/* args is the parent's validated command line of a component, unused for a builtin app. */
static void delegated_child_run(const delegated_role*role,cgroup_watch*cg,
	const char*display,const struct pkgd_builtin*builtin,char**args,int output,int error_fd){
	char display_copy[64];
	char*builtin_argv[4],**argv=args;
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct empty[2]={{0}};
	struct rlimit limit;
	int error=0;
	strlcpy(display_copy,display,sizeof(display_copy));
	if((error=cgroup_join(cg,0)))goto fail;
	sigset_t unblocked;

	/* The descriptor itself goes with the others below. */
	if(output>=0&&(dup2(output,STDOUT_FILENO)<0||dup2(output,STDERR_FILENO)<0)){
		error=errno;
		goto fail;
	}

	sigemptyset(&unblocked);
	for(int sig=1;sig<32;sig++){
		if(sig!=SIGKILL&&sig!=SIGSTOP&&signal(sig,SIG_DFL)==SIG_ERR){
			error=errno;
			goto fail;
		}
	}
	if(sigprocmask(SIG_SETMASK,&unblocked,NULL)<0){
		error=errno;
		goto fail;
	}
	if(builtin){
		builtin_argv[0]=(char*)builtin->executable;
		builtin_argv[1]="--display";
		builtin_argv[2]=display_copy;
		builtin_argv[3]=NULL;
		argv=builtin_argv;
	}
	if(!error&&setsid()<0)error=errno;
	if(!error&&prctl(PR_SET_SECUREBITS,SERVICE_SECUREBITS,0,0,0)<0)error=errno;
	if(!error&&setgroups(builtin?builtin->ngroups:role->group_count,
		builtin?builtin->groups:role->groups)<0)error=errno;
	uid_t uid=builtin?builtin->uid:role->uid;
	gid_t gid=builtin?builtin->uid:role->gid;
	if(!error&&setresgid(gid,gid,gid)<0)error=errno;
	if(!error&&setresuid(uid,uid,uid)<0)error=errno;
	if(!error&&(error=delegated_drop_bounding()))goto fail;
	if(!error&&capset(&header,empty)<0)error=errno;
	if(!error&&prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)<0)error=errno;
	if(!error&&prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)<0)error=errno;
	if(!error&&prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_SERVICE,
		"desktop-session",!strcmp(role->name,"assistive")?
		PR_AUX_GRANT_ACCESSIBILITY:0,0)<0)error=errno;
	if(!error){
		if(getrlimit(RLIMIT_NOFILE,&limit)<0)error=errno;
		else{
			int top=limit.rlim_cur<=65536?(int)limit.rlim_cur:65536;
			for(int fd=3;fd<top;fd++)if(fd!=error_fd)close(fd);
		}
	}
	if(!error){
		execv(argv[0],argv);
		error=errno;
	}
	fail:
	(void)write(error_fd,&error,sizeof(error));
	_exit(127);
}

/* When a running process took the launch, reused is set and cg stays empty. */
static int delegated_pkgd_launch(const char*app,const char*display,cgroup_watch*cg,pid_t*pid,bool*reused){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	char path[600];
	int bus=-1,fd=-1,error=0;
	int64_t value;
	if(!app||!delegated_identifier(app)||!cg||!pid)return EINVAL;
	if((size_t)snprintf(path,sizeof(path),"%s/cgroup.procs",cgroup_path(cg))>=sizeof(path))return ENAMETOOLONG;
	if((fd=open(path,O_WRONLY|O_CLOEXEC))<0)return errno;
	if((bus=ipcbus_create())<0){error=errno;close(fd);return error;}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,app);
	ipcbus_write_key(&writer,"display");ipcbus_write_string(&writer,display);
	ipcbus_write_key(&writer,"cgroup");ipcbus_write_fd(&writer,fd);
	ipcbus_write_map_end(&writer);
	if(writer.error)error=writer.error;
	else if(ipcbus_call_method_writer(bus,"/system/pkgd","LaunchDelegated",
		&writer,&reply)<0)error=errno;
	else if(reply.status<0)error=-reply.status;
	else if(!ipcbus_view_int(ipcbus_view_get(reply.value,"pid"),&value)||
		value<=0||value>INT_MAX)error=EPROTO;
	if(!error){
		*pid=(pid_t)value;
		if(!ipcbus_view_bool(ipcbus_view_get(reply.value,"reused"),reused))*reused=false;
	}
	if(bus>=0)ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
	if(bus>=0)ipcbus_destroy(bus);
	close(fd);
	return error;
}

static int delegated_pkgd_prepare_builtin(const char*app){
	ipcbus_writer writer;
	ipcbus_result reply={0};
	const char*id;
	size_t length;
	int bus=-1,error=0;
	if(!app||!delegated_identifier(app))return EINVAL;
	if((bus=ipcbus_create())<0)return errno;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,app);
	ipcbus_write_map_end(&writer);
	if(writer.error)error=writer.error;
	else if(ipcbus_call_method_writer(bus,"/system/pkgd","PrepareDelegated",
		&writer,&reply)<0)error=errno;
	else if(reply.status<0)error=-reply.status;
	else{
		id=ipcbus_view_string(ipcbus_view_get(reply.value,"builtin"),&length);
		if(ipcbus_view_count(reply.value)!=1||!id||length!=strlen(app)||
		   memcmp(id,app,length))error=EPROTO;
	}
	ipcbus_result_release(bus,&reply);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	return error;
}

/* A file the caller opened for writing: the manager opens no path for a component. */
static bool delegated_output_valid(int fd){
	struct stat st;
	int flags=fcntl(fd,F_GETFL);
	return flags>=0&&!(flags&O_PATH)&&((flags&O_ACCMODE)==O_WRONLY||(flags&O_ACCMODE)==O_RDWR)&&
		!fstat(fd,&st)&&S_ISREG(st.st_mode);
}

/* 0 for an app that was not started by a delegated launch. */
static uint64_t delegated_app_handle(pid_t pid){
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(process->app&&process->pid==pid)return process->handle;
	}
	return 0;
}

int service_spawn_delegated(const char*role_name,const char*display,
	const char*app,ipcbus_view args,int output,uint64_t*handle,pid_t*pid){
	const delegated_role*role=delegated_role_find(role_name);
	const struct pkgd_builtin*builtin=NULL;
	cgroup_watch*cg=NULL;
	delegated_process*process=NULL;
	char display_copy[24];
	char group[160];
	int error_fd[2]={-1,-1},outcome,error;
	pid_t child=-1;
	char**argv=NULL;
	if(!role||!delegated_display_identifier(display)||!handle||!pid)return EINVAL;
	if(role->app&&args.at)return EINVAL;
	if(output>=0&&(role->app||strcmp(role->name,"assistive")||!delegated_output_valid(output)))return EINVAL;
	strlcpy(display_copy,display,sizeof(display_copy));
	display=display_copy;
	if(role->app){
		if(!app||!delegated_identifier(app))return EINVAL;
		builtin=pkgd_builtin_find(app);
		uint64_t instance=sessions_new_id();
		if(!instance)return EAGAIN;
		if((size_t)snprintf(group,sizeof(group),"desktop-session/%s/apps/%llu",display,
			(unsigned long long)instance)>=sizeof(group))return ENAMETOOLONG;
	}else{
		if(app)return EINVAL;
		if((size_t)snprintf(group,sizeof(group),"desktop-session/%s/%s",display,
			role->component)>=sizeof(group))return ENAMETOOLONG;
	}
	if(builtin&&(error=delegated_pkgd_prepare_builtin(app)))return error;
	if(!role->app&&delegated_path_busy(group))return EBUSY;
	if(!(process=calloc(1,sizeof(*process))))return ENOMEM;
	process->handle=delegated_handle();
	strlcpy(process->display,display,sizeof(process->display));
	process->app=role->app;
	process->manager=!role->app&&!strcmp(role->name,"wm");
	if(!(cg=cgroup_open(group,&error,delegated_empty,process))){
		free(process);
		return error?:ENOMEM;
	}
	process->cg=cg;
	if(!role->app&&cgroup_populated(cg)){
		cgroup_close(cg);
		free(process);
		return EBUSY;
	}
	if(role->app&&!builtin){
		bool reused=false;
		error=delegated_pkgd_launch(app,display,cg,&child,&reused);
		if(error){cgroup_close(cg);free(process);return error;}
		if(reused){
			cgroup_close(cg);free(process);
			*handle=delegated_app_handle(child);
			*pid=child;
			return 0;
		}
		cgroup_note_populated(cg);
		process->pid=child;
		process->leader_reaped=true;
		*handle=process->handle;
		*pid=child;
		delegated_publish_app(process);
		return 0;
	}
	if(!role->app&&(error=delegated_argv_build(
		role->name,role->path,display,args,delegated_session_pid(),&argv
	))){cgroup_close(cg);free(process);return error;}
	if(pipe2(error_fd,O_CLOEXEC)<0){error=errno;delegated_argv_free(argv);cgroup_close(cg);free(process);return error;}
	if((child=fork())<0){
		error=errno;
		close(error_fd[0]);close(error_fd[1]);
		delegated_argv_free(argv);cgroup_close(cg);free(process);
		return error;
	}
	if(!child){
		close(error_fd[0]);
		delegated_child_run(role,cg,display,builtin,argv,output,error_fd[1]);
	}
	delegated_argv_free(argv);
	close(error_fd[1]);
	outcome=exec_outcome(error_fd[0]);
	close(error_fd[0]);
	if(outcome){
		(void)cgroup_signal(cg,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
		cgroup_close(cg);
		free(process);
		return outcome<0?-outcome:outcome;
	}
	process->pid=child;
	process->leader_reaped=false;
	process->listed=true;
	cgroup_note_populated(cg);
	list_queue_push(&delegated_processes,&process->node);
	child_watch(child,delegated_child_reaped,process);
	*handle=process->handle;
	*pid=child;
	return 0;
}

int service_signal_delegated(uint64_t handle,int signal_number){
	if(!handle||(signal_number!=SIGTERM&&signal_number!=SIGKILL&&signal_number!=SIGHUP))return EINVAL;
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(process->handle!=handle)continue;
		{
			int error=cgroup_signal(process->cg,signal_number);
			if(error)return error;
		}
		/* A stopped app would hold the signal until resumed. */
		if(process->paused&&!cgroup_signal(process->cg,SIGCONT))process->paused=false;
		return 0;
	}
	return ESRCH;
}

/* /proc's start time of pid, which tells it from a later process of that number. */
static int delegated_starttime(pid_t pid,uint64_t*starttime){
	char path[64],text[1024],*at,*end;
	ssize_t length;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return ESRCH;
	length=read(fd,text,sizeof(text)-1);
	close(fd);
	if(length<=0)return ESRCH;
	text[length]=0;
	if(!(at=strrchr(text,')')))return EPROTO;
	/* The name ends field 2; the start time is field 22. */
	for(unsigned field=2;field<22;field++)if(!(at=strchr(at+1,' ')))return EPROTO;
	*starttime=strtoull(at+1,&end,10);
	return end==at+1?EPROTO:0;
}

static bool delegated_holds(const delegated_process*process,pid_t pid){
	char path[600],line[32];
	bool found=false;
	FILE*file;
	if((size_t)snprintf(path,sizeof(path),"%s/cgroup.procs",cgroup_path(process->cg))>=sizeof(path))
		return false;
	if(!(file=fopen(path,"re")))return false;
	while(!found&&fgets(line,sizeof(line),file))found=strtol(line,NULL,10)==pid;
	fclose(file);
	return found;
}

/*
 * Stop or continue the app target is in, for a window manager: only an app of
 * its display, never a component. A delegated manager is known by caller, its
 * own process; with display, the caller is one the session runs as root.
 */
int service_pause_delegated(pid_t caller,const char*display,pid_t target,uint64_t starttime,bool pause){
	const delegated_process*manager=NULL;
	bool root=display!=NULL;
	uint64_t started;
	int error;
	for(list*l=delegated_processes.head;l&&!root&&!manager;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(process->manager&&!process->leader_reaped&&process->pid==caller)manager=process;
	}
	if(!root&&!manager)return EACCES;
	if(!root)display=manager->display;
	else if(!delegated_display_identifier(display))return EINVAL;
	if(target<=1)return EINVAL;
	/* A resume of what was paused needs no live process: the leader may have died. */
	for(list*l=delegated_processes.head;l&&!pause;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(!process->paused||process->paused_pid!=target||process->paused_start!=starttime||
			strcmp(process->display,display))continue;
		if((error=cgroup_signal(process->cg,SIGCONT)))return error;
		process->paused=false;
		delegated_unbind(process);
		return 0;
	}
	if((error=delegated_starttime(target,&started)))return error;
	if(started!=starttime)return ESRCH;
	for(list*l=delegated_processes.head;l;l=list_next(l)){
		delegated_process*process=container_of(l,delegated_process,node);
		if(!process->app||strcmp(process->display,display)||
			!delegated_holds(process,target))continue;
		/* Bound first: nothing may be left stopped that nobody would continue. */
		if(pause&&root&&(error=delegated_bind(process,caller)))return error;
		if((error=cgroup_signal(process->cg,pause?SIGSTOP:SIGCONT))){
			if(!process->paused)delegated_unbind(process);
			return error;
		}
		process->paused=pause;
		process->paused_pid=target,process->paused_start=starttime;
		if(!pause||!root)delegated_unbind(process);
		return 0;
	}
	return EPERM;
}

// start the action of stage, as the main process with main; 0, or an errno
static int spawn(unit*u,int stage,bool main){
	service*s=SVC(u);
	svc_action*a=s->actions[stage];
	int err[2],ready[2]={-1,-1},heartbeat[2]={-1,-1};
	int*fds=NULL,nfds=0,conn=-1,e=0;
	int output[2]={-1,-1};
	pid_t pid=-1;
	bool exec_failed=false;
	if(main&&(e=socket_handover(u,&fds,&nfds,&conn))){
		unit_set_reason(u,"cannot gather its sockets: %s",strerror(e));
		return e;
	}
	if(main&&s->bus_lease){
		if(!s->lease_bus){e=EACCES;goto out;}
		if(nfds){e=EINVAL;goto out;}
	}
	if(main&&s->bus_own){
		int*more;
		if(!(more=realloc(fds,(size_t)(nfds+1)*sizeof(*fds)))){e=ENOMEM;goto out;}
		fds=more;
		fds[nfds++]=bus_manager_fd();
	}
	if(pipe2(err,O_CLOEXEC)<0){
		e=errno;
		goto out;
	}
	if(main&&s->startup_pipe&&pipe2(ready,O_CLOEXEC)<0){
		e=errno;
		close(err[0]);
		close(err[1]);
		goto out;
	}
	if(main&&s->watchdog&&pipe2(heartbeat,O_CLOEXEC)<0){
		e=errno;
		close(err[0]);close(err[1]);
		close(ready[0]);close(ready[1]);
		goto out;
	}
	// read until there is no more, by init, which never waits on it; the service's end blocks as it should
	if(ready[0]>=0)(void)fcntl(ready[0],F_SETFL,O_NONBLOCK);
	if(heartbeat[0]>=0)(void)fcntl(heartbeat[0],F_SETFL,O_NONBLOCK);
	if(s->console==CON_LOG){
		if(log_service_streams(u->name,output)==0)
			s->log_write[0]=output[0],s->log_write[1]=output[1];
	}
	if((pid=fork())<0){
		e=errno;
	}else if(!pid){
		close(err[0]);
		if(ready[0]>=0)close(ready[0]);
		if(heartbeat[0]>=0)close(heartbeat[0]);
		child_run(u,s,a,err[1],fds,nfds,ready[1],heartbeat[1]);
	}
	for(unsigned i=0;i<2;i++)if(output[i]>=0)close(output[i]);
	s->log_write[0]=s->log_write[1]=-1;
	close(err[1]);
	if(conn>=0)close(conn);
	conn=-1;
	free(fds);
	fds=NULL;
	if(ready[1]>=0)close(ready[1]);
	if(heartbeat[1]>=0)close(heartbeat[1]);
	heartbeat[1]=-1;
	// exec closes the other end; an errno before that says why it did not happen, read once it has ended
	if(pid>0){
		int*keep=main?&s->main_exec_fd:&s->stage_exec_fd;
		int*said=main?&s->main_exec_error:&s->stage_exec_error;
		int outcome=exec_outcome(err[0]);
		if(outcome==-ETIMEDOUT){
			// it has not execed yet: what it says is heard when it has ended
			(void)fcntl(err[0],F_SETFL,O_NONBLOCK);
			if(*keep>=0)close(*keep);
			*keep=err[0];
			*said=0;
		}else{
			// it has execed, or could not: the pipe has told all it will
			if(*keep>=0)close(*keep);
			*keep=-1;
			*said=outcome;
			close(err[0]);
			if(outcome&&stage<=ST_START_POST){
				// it could not exec: what it says is told at once
				exec_failed=true;
				e=outcome;
			}
		}
	}else close(err[0]);
	out:
	if(main)s->lease_bus=0;
	if(conn>=0)close(conn);
	free(fds);
	if(e){
		if(ready[0]>=0)close(ready[0]);
		if(heartbeat[0]>=0)close(heartbeat[0]);
		if(heartbeat[1]>=0)close(heartbeat[1]);
		if(exec_failed){
			// what it could not run is why it is not up
			if(stage==ST_START)unit_set_reason(u,"it could not run %s: %s",a->argv[0],strerror(e));
			else unit_set_reason(u,"%s could not run %s: %s",stage_names[stage],a->argv[0],strerror(e));
		}else{
			unit_set_reason(u,"%s: %s: %s",stage_names[stage],a->argv[0],strerror(e));
		}
		// a child that could not exec is still there to be reaped
		if(pid>0){
			if(main)s->main_pid=pid;else{s->stage=stage;s->stage_pid=pid;}
			child_watch(pid,on_child,u);
		}
		return e;
	}
	if(main){
		s->main_pid=pid;
		s->ready_fd=ready[0];
		s->watchdog_fd=heartbeat[0];
	}else{
		s->stage=stage;
		s->stage_pid=pid;
		if(heartbeat[0]>=0)close(heartbeat[0]);
	}
	child_watch(pid,on_child,u);
	mgr_log(LOG_DEBUG,"%s: %s is %d",u->name,stage_names[stage],(int)pid);
	return 0;
}

static bool exit_ok(svc_action*a,int status){
	int code;
	if(!WIFEXITED(status))return false;
	code=WEXITSTATUS(status);
	return a->error_ok||(a->success[code/8]&(1<<(code%8)));
}

static void describe_status(char*buf,size_t len,int status){
	if(WIFEXITED(status))snprintf(buf,len,"exited with %d",WEXITSTATUS(status));
	else if(WIFSIGNALED(status))snprintf(buf,len,"killed by SIG%s",signal_name(WTERMSIG(status)));
	else snprintf(buf,len,"ended as %#x",status);
}

/* ------------------------------------------------------------- the stages */

static int start_main(unit*u);
static int start_done(unit*u);
static void stop_continue(unit*u);
static void stop_finish(unit*u);
static int exec_error(int *fd,int *said);

// run stage, or go straight on when the service has no such action; what it failed with
static int run_stage(unit*u,int stage){
	if(!SVC(u)->actions[stage])return 0;
	return spawn(u,stage,false);
}

static void close_ready(service*s){
	unwatch(s->ready_w);
	s->ready_w=NULL;
	if(s->ready_fd>=0)close(s->ready_fd);
	s->ready_fd=-1;
}

static void close_watchdog_pipe(service*s){
	unwatch(s->watchdog_w);
	s->watchdog_w=NULL;
	if(s->watchdog_fd>=0)close(s->watchdog_fd);
	s->watchdog_fd=-1;
}

static void close_watchdog(service*s){
	timer_cancel(&s->watchdog_timer);
	close_watchdog_pipe(s);
}

static void fail_start(unit*u){
	service*s=SVC(u);
	s->outcome=RES_FAILED;
	u->failing=true;
	s->stopping=true;
	unit_set_stopping(u);
	stop_continue(u);
}

/*
 * What came down the startup pipe so far, all there is of it now: 1 when
 * it said OK, -1 when it said something else or closed it, 0 for more.
 */
static int ready_read(service*s){
	for(;;){
		ssize_t n=read(s->ready_fd,s->ready_buf+s->ready_len,sizeof(s->ready_buf)-1-s->ready_len);
		if(n<0&&errno==EINTR)continue;
		if(n<0&&errno==EAGAIN)return 0;
		if(n<=0)return -1;
		s->ready_len+=(size_t)n;
		s->ready_buf[s->ready_len]=0;
		if(strstr(s->ready_buf,"OK\n"))return 1;
		if(s->ready_len>=sizeof(s->ready_buf)-1)return -1;
	}
}

static void on_ready(void*ctx,uint32_t ev){
	unit*u=ctx;
	service*s=SVC(u);
	int said=ready_read(s);
	(void)ev;
	if(!said)return;
	close_ready(s);
	// what it says while being stopped changes nothing of how it stops
	if(u->status!=STAT_STARTING)return;
	if(said>0){
		start_done(u);
		return;
	}
	unit_set_reason(u,s->ready_len?"it said it was ready with something else than OK":
		"it closed its startup pipe without saying it was ready");
	fail_start(u);
}

static void watchdog_fire(unit*u);
static void on_watchdog(void*ctx,uint32_t events);

/*
 * 1 for a heartbeat, 0 for none yet, -1 once the pipe has ended or failed.
 * A heartbeat read together with the end still counts; the end shows up again.
 */
static int watchdog_read(service*s){
	char buf[64];
	bool got=false;
	for(;;){
		ssize_t n=read(s->watchdog_fd,buf,sizeof(buf));
		if(n>0){got=true;continue;}
		if(n<0&&errno==EINTR)continue;
		if(got)return 1;
		return n<0&&errno==EAGAIN?0:-1;
	}
}

static bool watchdog_arm(unit*u){
	service*s=SVC(u);
	if(s->watchdog_fd<0)return true;
	s->watchdog_w=watch_fd(s->watchdog_fd,EPOLLIN|EPOLLHUP|EPOLLERR,
		on_watchdog,u);
	if(!s->watchdog_w)return false;
	timer_arm_in(&s->watchdog_timer,s->watchdog);
	return true;
}

static void on_watchdog(void*ctx,uint32_t events){
	unit*u=ctx;
	service*s=SVC(u);
	int got=watchdog_read(s);
	if(got>0)timer_arm_in(&s->watchdog_timer,s->watchdog);
	if(got<0||(events&(EPOLLHUP|EPOLLERR)))close_watchdog_pipe(s);
}

// a main process that has ended but is not reaped yet
static bool main_ended(const service*s){
	siginfo_t info={0};
	return s->main_pid>0&&!waitid(P_PID,(id_t)s->main_pid,&info,
		WEXITED|WNOHANG|WNOWAIT)&&info.si_pid==s->main_pid;
}

static void watchdog_deadline(mgr_timer*t){
	unit*u=t->ctx;
	if(u->status!=STAT_STARTING&&u->status!=STAT_RUNNING)return;
	service*s=SVC(u);
	int got=watchdog_read(s);
	if(got>0){
		timer_arm_in(&s->watchdog_timer,s->watchdog);
		return;
	}
	/*
	 * The timer can run before the SIGCHLD of the same wakeup: how it ended
	 * decides. What a daemon left running is still watched.
	 */
	if(main_ended(s)){
		timer_arm_in(&s->watchdog_timer,s->watchdog);
		return;
	}
	if(got<0)
		mgr_log(LOG_WARN,"%s: watchdog heartbeat pipe ended",u->name);
	watchdog_fire(u);
}

static void watchdog_fire(unit*u){
	service*s=SVC(u);
	if(shutting_down()||(u->status!=STAT_STARTING&&u->status!=STAT_RUNNING))return;
	close_watchdog(s);
	mgr_log(LOG_WARN,"%s: watchdog timed out",u->name);
	unit_set_reason(u,"watchdog timed out after %llu ms",
		(unsigned long long)s->watchdog);
	// a failed stop lets the unit's own restart mode, delay and limit decide
	s->outcome=RES_FAILED;
	u->failing=true;
	s->stopping=true;
	unit_set_stopping(u);
	stop_continue(u);
}

static void on_exec(void *ctx, uint32_t events)
{
	unit *u = ctx;
	service *s = SVC(u);
	int error;
	(void)events;
	unwatch(s->exec_w);
	s->exec_w = NULL;
	error = exec_error(&s->main_exec_fd, &s->main_exec_error);
	if (u->status != STAT_STARTING)
		return;
	if (error) {
		s->main_exec_error = error;
		unit_set_reason(u, "start: %s: %s", s->actions[ST_START]->argv[0], strerror(error));
		fail_start(u);
	} else
		start_done(u);
}

static int start_main(unit*u){
	service*s=SVC(u);
	int e=spawn(u,ST_START,true);
	if(e){
		fail_start(u);
		return e;
	}
	if(s->watchdog_fd>=0&&!watchdog_arm(u)){
		e=errno?errno:ENOMEM;
		close_watchdog(s);
		fail_start(u);
		return e;
	}
	if(s->mode!=MODE_FOREGROUND)return 0;
	if(s->ready_fd>=0){
		s->ready_len=0;
		if(s->test_fail==FAIL_READY_WATCH){
			s->test_fail=FAIL_NONE;
			errno=ENOMEM;
		}else
			s->ready_w=watch_fd(s->ready_fd,EPOLLIN|EPOLLHUP,on_ready,u);
		if(!s->ready_w){
			unit_set_reason(u,"cannot watch readiness: %s",strerror(errno));
			close_ready(s);
			fail_start(u);
		}
		return 0;
	}
	if(s->lease_managed&&s->main_exec_fd>=0){
		s->exec_w=watch_fd(s->main_exec_fd,EPOLLIN|EPOLLHUP,on_exec,u);
		if(!s->exec_w){
			unit_set_reason(u,"cannot watch start: %s",strerror(errno));
			fail_start(u);
		}
		return 0;
	}
	return start_done(u);
}

// starting is all done: the unit is up, but for a daemon that left nothing running
static void now_up(unit*u){
	service*s=SVC(u);
	if(s->mode==MODE_DAEMON&&s->main_pid<=0&&s->cg&&!cgroup_populated(s->cg)){
		unit_set_reason(u,"all of its processes ended");
		fail_start(u);
		return;
	}
	s->outcome=RES_SUCCESS;
	s->up=true;
	unit_set_active(u,s->mode==MODE_ONCE?STAT_STARTED:STAT_RUNNING);
}

// start ran as it should: start-post, then the unit is up
static int start_done(unit*u){
	service*s=SVC(u);
	if(s->actions[ST_START_POST]){
		int e=run_stage(u,ST_START_POST);
		if(e)fail_start(u);
		return e;
	}
	now_up(u);
	return 0;
}

/*
 * A step of stopping took longer than timeout_stop: a stage running is
 * killed, and stopping goes on once it is reaped; otherwise everything
 * left is.
 */
static void kill_fire(mgr_timer*t){
	unit*u=t->ctx;
	service*s=SVC(u);
	svc_action*a=s->actions[ST_START];
	if(s->stage_pid>0){
		mgr_log(LOG_WARN,"%s: %s did not end within %llu ms, killing it",
			u->name,stage_names[s->stage],(unsigned long long)u->timeout_stop);
		(void)kill(-s->stage_pid,SIGKILL);
		return;
	}
	mgr_log(LOG_WARN,"%s: did not stop within %llu ms, killing it",u->name,(unsigned long long)u->timeout_stop);
	if(s->cg)(void)cgroup_kill_all(s->cg);
	else if(s->main_pid>0)(void)kill(-s->main_pid,a->kill_sig);
}

// each step of stopping has timeout_stop to itself
static void stop_deadline(unit*u){
	service*s=SVC(u);
	timer_cancel(&s->kill_timer);
	if(u->timeout_stop)timer_arm_in(&s->kill_timer,u->timeout_stop);
}

// a stage of stopping, if the service has it; true while it runs
static bool stop_stage(unit*u,int stage){
	if(!SVC(u)->actions[stage]||spawn(u,stage,false))return false;
	stop_deadline(u);
	return true;
}

static bool anything_left(service*s);

// how often what is left is told again while it is stopped
#define TERM_AGAIN_MS 250

static bool told(service*s,pid_t pid){
	for(size_t i=0;i<s->ntold;i++)if(s->told[i]==pid)return true;
	return false;
}

// sig to pid unless it was told before, which it is then remembered as; false when there is no room to
static bool tell(service*s,pid_t pid,int sig){
	if(told(s,pid))return true;
	if(s->ntold==s->told_cap){
		size_t cap=s->told_cap?s->told_cap*2:16;
		pid_t*more=realloc(s->told,cap*sizeof(*more));
		// told again next time, which is better than never
		if(!more)return false;
		s->told=more;
		s->told_cap=cap;
	}
	s->told[s->ntold++]=pid;
	(void)kill(pid,sig);
	// a stopped process wakes to take a terminating signal
	if(sig!=SIGKILL&&sig!=SIGCONT)(void)kill(pid,SIGCONT);
	return true;
}

// sig to each process in its group not told before
static void signal_new(service*s,int sig){
	static pid_t pids[4096];
	size_t n=cgroup_pids(s->cg,pids,sizeof(pids)/sizeof(*pids));
	for(size_t i=0;i<n&&tell(s,pids[i],sig);i++);
}

/*
 * Whatever is left of it: told to go, and killed if it does not by the
 * deadline set the first time. Looked at again whenever stopping is with
 * something left, as when the main process ended, and every so often until
 * it is gone: one forked while a signal went round was not among those it
 * went to, and its forking may tell init of nothing. Each process is told
 * once, as a second stop-sig means hurry up to some, and to all of them an
 * interruption of what they do to stop well.
 */
static void terminate(unit*u){
	service*s=SVC(u);
	int sig=s->actions[ST_START]->stop_sig;
	if(!s->stop_sent){
		s->stop_sent=true;
		s->ntold=0;
		// without a group, its main process's group, once
		if(!s->cg&&s->main_pid>0)(void)kill(-s->main_pid,sig);
		// one just started may not be in its group yet
		else if(s->main_pid>0)(void)tell(s,s->main_pid,sig);
		stop_deadline(u);
	}
	if(s->cg)signal_new(s,sig);
	if(!s->term_timer.armed)timer_arm_in(&s->term_timer,TERM_AGAIN_MS);
}

static void stop_continue(unit*u);

static void term_fire(mgr_timer*t){
	unit*u=t->ctx;
	service*s=SVC(u);
	// only while stopping, with nothing else to wait for
	if(!s->stopping||s->stage_pid>0)return;
	// all gone, which it may see before the group's events say so: stopping goes on from here
	if(!anything_left(s)){
		stop_continue(u);
		return;
	}
	// what forked since it was told to stop is told too; what stop-post left was killed already
	if(s->stop_sent&&s->stage<ST_STOP_POST)terminate(u);
	else timer_arm_in(&s->term_timer,TERM_AGAIN_MS);
}

static bool anything_left(service*s){
	return s->main_pid>0||s->stage_pid>0||(s->cg&&cgroup_populated(s->cg));
}

/*
 * Stopping goes on from wherever it is: stop-pre, then stop or a signal
 * to everything, until nothing is left, then stop-post.
 */
static void stop_continue(unit*u){
	service*s=SVC(u);
	if(s->stage_pid>0){
		// a stage of starting is cut short; one of stopping, or a reload, is waited for
		if(s->stage<ST_STOP_PRE&&!s->stage_cut){
			s->stage_cut=true;
			(void)kill(s->stage_pid,SIGTERM);
			stop_deadline(u);
		}else if(!s->kill_timer.armed)stop_deadline(u);
		return;
	}
	switch(s->stage){
		case ST_NONE:
		case ST_START_PRE:
		case ST_START:
		case ST_START_POST:
		case ST_RELOAD:
		case ST_RESTART:
			s->stage=ST_STOP_PRE;
			// stop-pre only for what got as far as starting
			if((s->up||s->main_pid>0)&&stop_stage(u,ST_STOP_PRE))return;
			/* fall through */
		case ST_STOP_PRE:
			s->stage=ST_STOP;
			// a run-once service is up with nothing running, and stop still undoes it
			if((s->up||s->main_pid>0||(s->cg&&cgroup_populated(s->cg)))&&stop_stage(u,ST_STOP))return;
			/* fall through */
		case ST_STOP:
			if(anything_left(s)){
				terminate(u);
				return;
			}
			s->stage=ST_STOP_POST;
			if(stop_stage(u,ST_STOP_POST))return;
			/* fall through */
		default:
			// what stop-post left behind goes too, and the group is empty when it is stopped
			if(s->cg&&cgroup_populated(s->cg)){
				(void)cgroup_kill_all(s->cg);
				if(!s->kill_timer.armed)stop_deadline(u);
				// looked at again, should the group's events not tell of it going
				if(!s->term_timer.armed)timer_arm_in(&s->term_timer,TERM_AGAIN_MS);
				return;
			}
			stop_finish(u);
	}
}

static void stop_finish(unit*u){
	service*s=SVC(u);
	unit_result result=s->outcome?:RES_SUCCESS;
	s->lease_bus=0;
	s->client_bus=0;
	timer_cancel(&s->kill_timer);
	timer_cancel(&s->term_timer);
	close_watchdog(s);
	unwatch(s->exec_w);
	s->exec_w = NULL;
	close_ready(s);
	// what the children said about their exec is of no use to a service that is down
	if(s->stage_exec_fd>=0)close(s->stage_exec_fd);
	if(s->main_exec_fd>=0)close(s->main_exec_fd);
	s->stage_exec_fd=s->main_exec_fd=-1;
	s->stage_exec_error=s->main_exec_error=0;
	cgroup_close(s->cg);
	s->cg=NULL;
	s->stage=ST_NONE;
	s->main_pid=0;
	s->stopping=false;
	s->stop_sent=false;
	s->stage_cut=false;
	s->up=false;
	s->outcome=RES_NONE;
	log_service_stopped(u->name);
	unit_set_stopped(u,result,NULL);
}

static void on_empty(void*ctx){
	unit*u=ctx;
	service*s=SVC(u);
	if(s->stopping){
		stop_continue(u);
		return;
	}
	// a daemon whose processes are all gone is gone
	if(s->mode==MODE_DAEMON&&u->status==STAT_RUNNING&&s->main_pid<=0){
		unit_set_reason(u,"all of its processes ended");
		s->outcome=RES_FAILED;
		s->stopping=true;
		unit_set_stopping(u);
		stop_continue(u);
	}
}

/*
 * Why the child that ended could not exec, 0 when it did: from the pipe it
 * had, or from what it already said on it. Ended, it has written all it
 * will or closed it at exec, so this does not wait. The pipe is closed
 * either way.
 */
static int exec_error(int*fd,int*said){
	int e=0;
	if(*fd>=0){
		if(read(*fd,&e,sizeof(e))!=(ssize_t)sizeof(e))e=0;
		close(*fd);
		*fd=-1;
	}else e=*said;
	*said=0;
	return e;
}

// how it ended, or that it never ran, and why
static void describe_end(char*buf,size_t len,int status,int exec_e,const svc_action*a){
	if(exec_e)snprintf(buf,len,"could not run %s: %s",a&&a->argv?a->argv[0]:"it",strerror(exec_e));
	else describe_status(buf,len,status);
}

static void main_exited(unit*u,int status,int exec_e){
	service*s=SVC(u);
	svc_action*a=s->actions[ST_START];
	char how[160];
	/*
	 * Ended by what stopping it sends, its stop signal or the SIGTERM a
	 * stop action such as pkill sends, while it was being stopped: it
	 * ended as asked, not failed.
	 */
	bool ok=exit_ok(a,status)||((s->stop_sent||s->stopping)&&WIFSIGNALED(status)&&
		(WTERMSIG(status)==a->stop_sig||WTERMSIG(status)==SIGTERM));
	s->main_pid=0;
	s->main_status=status;
	/* Their groups are below the unit's own, which stopping signals: end them with their session. */
	if(!strcmp(u->name,"desktop-session"))delegated_stop_all();
	describe_end(how,sizeof(how),status,exec_e,a);
	if(s->stopping){
		if(!ok&&!s->outcome)s->outcome=RES_FAILED;
		stop_continue(u);
		return;
	}
	switch(s->mode){
		case MODE_FOREGROUND:
			if(!ok)unit_set_reason(u,"it %s",how);
			s->outcome=ok?RES_SUCCESS:RES_FAILED;
			// its end is the service's: the rest goes with it
			s->stopping=true;
			/*
			 * Still waiting for it to say it was ready: it never was, unless
			 * it said so just before it ended and this is heard first.
			 */
			if(u->status==STAT_STARTING&&!(s->ready_fd>=0&&ready_read(s)>0)){
				u->failing=true;
				if(ok)unit_set_reason(u,"it ended before it was ready");
			}
			unit_set_stopping(u);
			stop_continue(u);
			break;
		case MODE_DAEMON:
		case MODE_ONCE:
			if(ok&&s->mode==MODE_ONCE&&u->status==STAT_STARTING)
				close_watchdog(s);
			/*
			 * Waiting to be stopped meanwhile: it is not started on, but what
			 * it did is there to undo, so stop still runs.
			 */
			if(u->status!=STAT_STARTING){
				if(ok)s->up=true;
				break;
			}
			if(!ok){
				unit_set_reason(u,"start %s",how);
				fail_start(u);
				break;
			}
			// u may be gone after it
			start_done(u);
			break;
	}
}

static void stage_exited(unit*u,int status,int exec_e){
	service*s=SVC(u);
	int stage=s->stage;
	svc_action*a=s->actions[stage];
	bool ok=a&&exit_ok(a,status);
	char how[160];
	s->stage_pid=0;
	describe_end(how,sizeof(how),status,exec_e,a);
	if(stage==ST_RELOAD||stage==ST_RESTART){
		s->stage=ST_NONE;
		if(!ok)mgr_log(LOG_WARN,"%s: %s %s",u->name,stage_names[stage],how);
		if(s->stopping)stop_continue(u);
		return;
	}
	if(s->stopping){
		if(!ok&&stage>=ST_STOP_PRE)mgr_log(LOG_WARN,"%s: %s %s",u->name,stage_names[stage],how);
		timer_cancel(&s->kill_timer);
		// on from where it is: after stop-post, only what it left behind
		stop_continue(u);
		return;
	}
	// waiting to be stopped meanwhile: nothing more is started, but what got done is undone by stop
	if(u->status!=STAT_STARTING){
		if(ok&&stage==ST_START_POST)s->up=true;
		s->stage=ST_NONE;
		return;
	}
	if(!ok){
		unit_set_reason(u,"%s %s",stage_names[stage],how);
		fail_start(u);
		return;
	}
	s->stage=ST_NONE;
	if(stage==ST_START_PRE)start_main(u);
	else if(stage==ST_START_POST)now_up(u);
}

static void on_child(void*ctx,pid_t pid,int status){
	unit*u=ctx;
	service*s=SVC(u);
	if(pid==s->main_pid){
		int error=s->main_exec_error;
		unwatch(s->exec_w);
		s->exec_w=NULL;
		if(!error)error=exec_error(&s->main_exec_fd,&s->main_exec_error);
		s->main_exec_error=0;
		main_exited(u,status,error);
	}else if(pid==s->stage_pid)
		stage_exited(u,status,exec_error(&s->stage_exec_fd,&s->stage_exec_error));
}

bool service_client_bound(uint64_t owner)
{
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		service*s=u->type==UNIT_SERVICE?SVC(u):NULL;
		if(s&&s->client_bus==owner)return true;
	}
	return false;
}

/* ---------------------------------------------------------------- the ops */

static int service_start(unit*u){
	service*s=SVC(u);
	int error=0;
	s->outcome=RES_NONE;
	s->main_exec_error = 0;
	s->stopping=false;
	s->stop_sent=false;
	s->stage_cut=false;
	s->up=false;
	s->stage=ST_NONE;
	s->kill_timer.fn=kill_fire;
	s->kill_timer.ctx=u;
	s->term_timer.fn=term_fire;
	s->term_timer.ctx=u;
	s->watchdog_timer.fn=watchdog_deadline;
	s->watchdog_timer.ctx=u;
	if(!s->cg&&s->test_fail==FAIL_CGROUP_CREATE)error=EPERM;
	else if(!s->cg)s->cg=cgroup_open(u->name,&error,on_empty,u);
	if(!s->cg){
		if(!error)error=ENOMEM;
		mgr_log(LOG_ERR,"%s: cannot create its control group: %s",u->name,strerror(error));
		unit_set_reason(u,"cannot create its control group: %s",strerror(error));
		return error;
	}
	// what an earlier run left behind does not belong to this one
	else if(cgroup_populated(s->cg))(void)cgroup_kill_all(s->cg);
	if(s->actions[ST_START_PRE]){
		int e=run_stage(u,ST_START_PRE);
		if(e){
			fail_start(u);
			return e;
		}
		return 0;
	}
	return start_main(u);
}

static void service_stop(unit*u){
	service*s=SVC(u);
	uint64_t client=s->client_bus;
	if(!strcmp(u->name,"confd"))config_flush();
	if(!strcmp(u->name,"desktop-session"))delegated_stop_all();
	timer_cancel(&s->watchdog_timer);
	s->lease_bus=0;
	s->client_bus=0;
	if(client&&!service_client_bound(client))bus_client_unlink(client);
	s->stopping=true;
	stop_continue(u);
}

static int service_reload(unit*u){
	service*s=SVC(u);
	if(!s->actions[ST_RELOAD])return ENOTSUP;
	if(s->stage_pid>0)return EBUSY;
	return spawn(u,ST_RELOAD,false);
}

// its restart action, run as a reload is, while it stays up; without one, a stop and a start
static int service_restart(unit*u){
	service*s=SVC(u);
	if(!s->actions[ST_RESTART])return ENOTSUP;
	if(s->stage_pid>0)return EBUSY;
	return spawn(u,ST_RESTART,false);
}

static void service_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	service*s=SVC(u);
	static const char*const modes[]={"once","daemon","foreground"};
	pid_t pids[64];
	size_t n;
	ipcbus_write_key(w,"mode");
	ipcbus_write_string(w,modes[s->mode]);
	ipcbus_write_key(w,"main-pid");
	ipcbus_write_int(w,s->main_pid);
	if(s->cg){
		ipcbus_write_key(w,"cgroup");
		ipcbus_write_string(w,cgroup_path(s->cg));
		n=cgroup_pids(s->cg,pids,64);
		ipcbus_write_key(w,"pids");
		ipcbus_write_array_begin(w);
		for(size_t i=0;i<n;i++)ipcbus_write_int(w,pids[i]);
		ipcbus_write_array_end(w);
	}
}

const unit_ops service_ops={
	.parse=service_parse,
	.start=service_start,
	.stop=service_stop,
	.reload=service_reload,
	.restart=service_restart,
	.describe=service_describe,
	.free=service_free,
};
