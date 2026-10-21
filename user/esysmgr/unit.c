/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Units, their status, and when they may start and must stop
 *
 * Starting a unit marks it and everything it requires or wants as
 * waiting; stopping one marks it and everything that requires it. Then
 * unit_dispatch moves whatever may move, until nothing does:
 *
 *   - a unit starts once all it requires is up, and all it comes after is
 *     neither waiting nor starting; one whose required unit failed, or is
 *     not there, fails with it rather than waiting for good;
 *   - a unit stops once all that requires it is down, and all that comes
 *     after it has stopped, which is the start order backwards;
 *   - a unit that conflicts with one being started is stopped.
 *
 * A unit that goes down by itself is restarted as its restart policy
 * says, at most restart_limit times in restart_interval; one that is not
 * takes down what requires it. A restart asked for is a stop and a start,
 * of what requires the unit too. Starting and running time out as the
 * unit says.
 */
#include<errno.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include"esysmgr.h"

list_queue units=list_queue_initiator;
list_queue deps=list_queue_initiator;
void(*unit_on_change)(unit*u);

// set while a stop is part of a restart, so it is followed by a start
#define FLAG_RESTART 0x1

static const char*const type_names[UNIT_TYPES]={
	[UNIT_GROUP]="group",[UNIT_ACTION]="action",[UNIT_SERVICE]="service",
	[UNIT_MOUNT]="mount",[UNIT_TIMER]="timer",[UNIT_SOCKET]="socket",
};

static const char*const status_names[STAT_COUNT]={
	[STAT_STOPPED]="stopped",[STAT_START_WAITING]="start-waiting",[STAT_STARTING]="starting",
	[STAT_STARTED]="started",[STAT_RUNNING]="running",[STAT_STOP_WAITING]="stop-waiting",
	[STAT_STOPPING]="stopping",
};

const char*unit_type_name(unit_type type){
	return type<UNIT_TYPES?type_names[type]:"?";
}

bool unit_type_parse(const char*name,unit_type*type){
	for(int i=0;i<UNIT_TYPES;i++)if(!strcmp(type_names[i],name)){
		*type=(unit_type)i;
		return true;
	}
	return false;
}

const char*unit_status_name(unit_status status){
	return status<STAT_COUNT?status_names[status]:"?";
}

const char*unit_result_name(unit_result result){
	switch(result){
		case RES_SUCCESS:return "success";
		case RES_FAILED:return "failed";
		case RES_SKIPPED:return "skipped";
		default:return "none";
	}
}

unit*unit_find(const char*name){
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(!strcmp(u->name,name))return u;
	}
	return NULL;
}

bool unit_active(const unit*u){
	return u->status==STAT_RUNNING||u->status==STAT_STARTED;
}

bool unit_inactive(const unit*u){
	return u->status==STAT_STOPPED;
}

size_t unit_deps(const unit*u,dep_kind kind,bool reverse,unit**out,size_t cap){
	size_t n=0;
	for(list*l=deps.head;l;l=list_next(l)){
		dep*d=container_of(l,dep,node);
		unit*other;
		if(d->kind!=kind||strcmp(reverse?d->to:d->from,u->name))continue;
		if(!(other=unit_find(reverse?d->from:d->to))||other==u)continue;
		if(n<cap)out[n]=other;
		n++;
	}
	return n;
}

#define DEPS_MAX 256

void unit_set_reason(unit*u,const char*fmt,...){
	char buf[256];
	va_list ap;
	va_start(ap,fmt);
	vsnprintf(buf,sizeof(buf),fmt,ap);
	va_end(ap);
	free(u->reason);
	u->reason=strdup(buf);
}

static void set_status(unit*u,unit_status status){
	if(u->status==status)return;
	mgr_log(LOG_DEBUG,"%s: %s -> %s",u->name,unit_status_name(u->status),unit_status_name(status));
	u->status=status;
	u->since=now_ms();
	// its sockets listen again once it is down, however it got there, or done if it runs once
	if((status==STAT_STOPPED||status==STAT_STARTED)&&u->type==UNIT_SERVICE)for(list*l=units.head;l;l=list_next(l)){
		unit*o=container_of(l,unit,node);
		const char*target=socket_target(o);
		if(target&&!strcmp(target,u->name))socket_service_stopped(o);
	}
	if(unit_on_change)unit_on_change(u);
}

static void restart_fire(mgr_timer*t);
static void timeout_fire(mgr_timer*t);
// a unit that is gone from the files goes once it is down
static void forget(unit*u);
static void condition_fire(mgr_timer*t);

// timers point back at their unit, set wherever a unit is made
static void unit_timers(unit*u){
	u->restart_timer.fn=restart_fire;
	u->restart_timer.ctx=u;
	u->timeout_timer.fn=timeout_fire;
	u->timeout_timer.ctx=u;
	u->condition_timer.fn=condition_fire;
	u->condition_timer.ctx=u;
}

static void mark_start(unit*u,unsigned depth);

static void mark_stop(unit*u,unsigned flags,unsigned depth){
	unit*others[DEPS_MAX];
	size_t n;
	if(depth>64)return;
	// waiting to start, a restart has nothing to stop and goes on waiting
	if((flags&FLAG_RESTART)&&u->status==STAT_START_WAITING)return;
	if(!(flags&FLAG_RESTART))u->wanted=false;
	if(u->restarting){
		u->restarting=false;
		timer_cancel(&u->restart_timer);
	}
	switch(u->status){
		case STAT_START_WAITING:
			// it never began: nothing to undo
			timer_cancel(&u->condition_timer);
			set_status(u,STAT_STOPPED);
			break;
		case STAT_STARTING:
		case STAT_RUNNING:
		case STAT_STARTED:
			if(flags&FLAG_RESTART)u->restart_after_stop=true;
			set_status(u,STAT_STOP_WAITING);
			break;
		case STAT_STOP_WAITING:
		case STAT_STOPPING:
			// a stop asked for while it stops anyway is no restart; a restart is one
			u->restart_after_stop=(flags&FLAG_RESTART)!=0;
			return;
		default:return;
	}
	// what requires it goes down first, and comes back with it on a restart
	n=unit_deps(u,DEP_REQUIRES,true,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)mark_stop(others[i],flags,depth+1);
}

static void mark_start(unit*u,unsigned depth){
	unit*others[DEPS_MAX];
	size_t n;
	if(depth>64)return;
	u->wanted=true;
	if(u->status==STAT_STOP_WAITING||u->status==STAT_STOPPING){
		// up again once it is down
		u->restart_after_stop=true;
		return;
	}
	if(u->status!=STAT_STOPPED)return;
	if(u->restarting){
		u->restarting=false;
		timer_cancel(&u->restart_timer);
	}
	u->result=RES_NONE;
	free(u->reason);
	u->reason=NULL;
	set_status(u,STAT_START_WAITING);
	n=unit_deps(u,DEP_REQUIRES,false,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)mark_start(others[i],depth+1);
	n=unit_deps(u,DEP_WANTS,false,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)mark_start(others[i],depth+1);
	// a conflict goes, whichever of the two names the other
	n=unit_deps(u,DEP_CONFLICTS,false,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)mark_stop(others[i],0,depth+1);
	n=unit_deps(u,DEP_CONFLICTS,true,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)mark_stop(others[i],0,depth+1);
}

int unit_start(unit*u){
	if(!u)return ENOENT;
	if(shutting_down()&&u->type!=UNIT_ACTION)return ESHUTDOWN;
	mark_start(u,0);
	unit_dispatch();
	return 0;
}

int unit_stop(unit*u){
	if(!u)return ENOENT;
	mark_stop(u,0,0);
	unit_dispatch();
	return 0;
}

int unit_activate(unit*u,bool*started){
	bool go=true;
	int r=0;
	if(!u)return ENOENT;
	switch(u->status){
		case STAT_START_WAITING:
		case STAT_STARTING:
		case STAT_RUNNING:
			go=false;
			break;
		case STAT_STARTED:
			// a run-once service that ran runs again; a group up stays up
			if((go=u->type==UNIT_SERVICE))r=unit_restart(u);
			break;
		default:
			r=unit_start(u);
	}
	if(started)*started=go&&!r;
	return r;
}

void unit_stop_all(void){
	// marking frees nothing, so the walk is safe; the dispatch after it may
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(u->type!=UNIT_ACTION)mark_stop(u,0,0);
	}
	unit_dispatch();
}

int unit_restart(unit*u){
	if(!u)return ENOENT;
	if(unit_inactive(u)||u->status==STAT_START_WAITING)return unit_start(u);
	u->wanted=true;
	mark_stop(u,FLAG_RESTART,0);
	unit_dispatch();
	return 0;
}

int unit_reload(unit*u){
	if(!u)return ENOENT;
	if(!unit_active(u))return EAGAIN;
	if(!u->ops->reload)return ENOTSUP;
	return u->ops->reload(u);
}

static bool path_check(char**paths,bool(*ok)(const struct stat*st,bool exists)){
	for(size_t i=0;paths&&paths[i];i++){
		struct stat st;
		bool exists=stat(paths[i],&st)==0;
		if(!ok(&st,exists))return false;
	}
	return true;
}

static bool is_there(const struct stat*st,bool exists){(void)st;return exists;}
static bool not_there(const struct stat*st,bool exists){(void)st;return !exists;}
static bool is_char(const struct stat*st,bool exists){return exists&&S_ISCHR(st->st_mode);}
static bool is_dir(const struct stat*st,bool exists){return exists&&S_ISDIR(st->st_mode);}

static bool conditions_hold(unit*u){
	return path_check(u->cond_path_exists,is_there)&&path_check(u->cond_path_not_exists,not_there)&&
		path_check(u->cond_char_device,is_char)&&path_check(u->cond_directory,is_dir);
}

// what a required unit's state means to one waiting for it: 1 up, 0 wait, -1 never
static int required_state(unit*t){
	switch(t->status){
		case STAT_RUNNING:
		case STAT_STARTED:
			return 1;
		case STAT_START_WAITING:
		case STAT_STARTING:
			return 0;
		case STAT_STOP_WAITING:
		case STAT_STOPPING:
			return t->restart_after_stop?0:-1;
		default:
			if(t->restarting)return 0;
			// done already, as one that ran its course does
			return t->result==RES_SUCCESS||t->result==RES_SKIPPED?1:-1;
	}
}

/*
 * Whether from, waiting in status, waits on to through what it requires
 * or comes after, starting, or what requires it or comes after it,
 * stopping: when to waits on from as well, neither ever would move.
 */
static unsigned visit_mark;

static bool waits_on(unit*from,unit*to,unit_status status,unsigned depth){
	if(from==to)return true;
	if(depth>64||from->status!=status||from->visit==visit_mark)return false;
	from->visit=visit_mark;
	for(list*l=deps.head;l;l=list_next(l)){
		dep*d=container_of(l,dep,node);
		bool starting=status==STAT_START_WAITING;
		unit*o;
		if(d->kind!=DEP_REQUIRES&&d->kind!=DEP_AFTER)continue;
		if(strcmp(starting?d->from:d->to,from->name))continue;
		if((o=unit_find(starting?d->to:d->from))&&waits_on(o,to,status,depth+1))return true;
	}
	return false;
}

// u, waiting in its status, need not wait on other, which waits on u
static bool cycle(unit*u,unit*other){
	visit_mark++;
	if(!waits_on(other,u,u->status,0))return false;
	mgr_log(LOG_WARN,"%s and %s wait on each other: %s goes on without",u->name,other->name,u->name);
	return true;
}

static bool stopping(const unit*u){
	return u->status==STAT_STOP_WAITING||u->status==STAT_STOPPING;
}

// true when it moved
static bool try_start(unit*u){
	unit*others[DEPS_MAX];
	size_t n;
	for(list*l=deps.head;l;l=list_next(l)){
		dep*d=container_of(l,dep,node);
		if(d->kind==DEP_REQUIRES&&!strcmp(d->from,u->name)&&!unit_find(d->to)){
			unit_set_reason(u,"requires %s, which there is not",d->to);
			unit_set_stopped(u,RES_FAILED,NULL);
			return true;
		}
	}
	n=unit_deps(u,DEP_REQUIRES,false,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++){
		int s=required_state(others[i]);
		if(s<0){
			unit_set_reason(u,"requires %s, which %s",others[i]->name,
				others[i]->result==RES_FAILED?"failed":"is not up");
			unit_set_stopped(u,RES_FAILED,NULL);
			return true;
		}
		if(!s&&!cycle(u,others[i]))return false;
	}
	n=unit_deps(u,DEP_AFTER,false,others,DEPS_MAX);
	for(size_t i=0;i<n&&i<DEPS_MAX;i++)
		if(others[i]->status==STAT_STARTING||(others[i]->status==STAT_START_WAITING&&!cycle(u,others[i])))return false;
	// what it conflicts with is all the way down first, whichever names the other
	for(int reverse=0;reverse<2;reverse++){
		n=unit_deps(u,DEP_CONFLICTS,reverse,others,DEPS_MAX);
		for(size_t i=0;i<n&&i<DEPS_MAX;i++)if(stopping(others[i]))return false;
	}
	if(!conditions_hold(u)){
		if(u->condition_retry){
			if(!u->condition_timer.armed)timer_arm_in(&u->condition_timer,u->condition_retry);
			return false;
		}
		unit_set_reason(u,"its conditions do not hold");
		unit_set_stopped(u,RES_SKIPPED,NULL);
		return true;
	}
	timer_cancel(&u->condition_timer);
	set_status(u,STAT_STARTING);
	if(u->timeout_start)timer_arm_in(&u->timeout_timer,u->timeout_start);
	if(u->ops->start&&u->ops->start(u)){
		if(u->status==STAT_STARTING){
			if(!u->reason)unit_set_reason(u,"it could not be started");
			unit_set_stopped(u,RES_FAILED,NULL);
		}
	}
	return true;
}

static bool try_stop(unit*u){
	unit*others[DEPS_MAX];
	size_t n;
	// what requires it, or was started after it, stops before it
	for(int kind=0;kind<2;kind++){
		n=unit_deps(u,kind?DEP_AFTER:DEP_REQUIRES,true,others,DEPS_MAX);
		for(size_t i=0;i<n&&i<DEPS_MAX;i++)
			if(others[i]->status==STAT_STOPPING||(others[i]->status==STAT_STOP_WAITING&&!cycle(u,others[i])))return false;
	}
	timer_cancel(&u->timeout_timer);
	set_status(u,STAT_STOPPING);
	if(u->ops->stop)u->ops->stop(u);
	else unit_set_stopped(u,RES_SUCCESS,NULL);
	return true;
}

static bool dispatching,again;

void unit_dispatch(void){
	// re-entered from a unit's start or stop: the running pass goes round again
	if(dispatching){
		again=true;
		return;
	}
	dispatching=true;
	do{
		again=false;
		for(list*l=units.head,*next;l;l=next){
			unit*u=container_of(l,unit,node);
			next=list_next(l);
			if(u->status==STAT_START_WAITING&&try_start(u))again=true;
			else if(u->status==STAT_STOP_WAITING&&try_stop(u))again=true;
			// down without going through unit_set_stopped, as one stopped while it waited to start
			else if(u->status==STAT_STOPPED&&!u->wanted&&!u->restarting&&(!u->loaded||u->pending)){
				if(u->loaded)unit_apply_pending(u);
				else forget(u);
				again=true;
			}
		}
	}while(again);
	dispatching=false;
	shutdown_dispatch();
}

void unit_set_active(unit*u,unit_status status){
	if(u->status!=STAT_STARTING)return;
	timer_cancel(&u->timeout_timer);
	set_status(u,status);
	if(u->result==RES_NONE)u->result=RES_SUCCESS;
	if(u->timeout_running)timer_arm_in(&u->timeout_timer,u->timeout_running);
	mgr_log(LOG_INFO,"%s: %s",u->name,status==STAT_RUNNING?"running":"started");
	unit_dispatch();
}

void unit_set_stopping(unit*u){
	if(u->status==STAT_STOPPING||u->status==STAT_STOPPED)return;
	timer_cancel(&u->timeout_timer);
	set_status(u,STAT_STOPPING);
}

static bool restart_due(unit*u,unit_result result){
	uint64_t now=now_ms();
	unsigned recent=0;
	switch(u->restart){
		case RESTART_ALWAYS:break;
		case RESTART_FAILED:if(result!=RES_FAILED)return false;break;
		case RESTART_SUCCESS:if(result!=RES_SUCCESS)return false;break;
		default:return false;
	}
	if(!u->restart_limit)return true;
	for(unsigned i=0;i<u->restart_count&&i<RESTART_LIMIT_MAX;i++)
		if(now-u->restart_times[i]<u->restart_interval)recent++;
	if(recent>=u->restart_limit){
		unit_set_reason(u,"restarted %u times within %llu ms, given up",recent,(unsigned long long)u->restart_interval);
		return false;
	}
	u->restart_times[u->restart_count++%RESTART_LIMIT_MAX]=now;
	return true;
}


void unit_set_stopped(unit*u,unit_result result,const char*reason){
	unit*others[DEPS_MAX];
	bool failing=u->failing,again_start=u->restart_after_stop;
	size_t n;
	if(u->status==STAT_STOPPED&&result==RES_NONE)return;
	timer_cancel(&u->timeout_timer);
	if(reason)unit_set_reason(u,"%s",reason);
	u->failing=false;
	u->restart_after_stop=false;
	u->result=failing?RES_FAILED:result;
	set_status(u,STAT_STOPPED);
	if(u->result==RES_FAILED)mgr_log(LOG_WARN,"%s: failed%s%s",u->name,u->reason?": ":"",u->reason?:"");
	else mgr_log(LOG_INFO,"%s: stopped",u->name);
	// a reload kept its new form for when it is down: whatever comes next is in it
	if(u->loaded&&u->pending)unit_apply_pending(u);
	if(again_start&&u->loaded&&!shutting_down()){
		mark_start(u,0);
		unit_dispatch();
		return;
	}
	if(u->wanted&&u->loaded&&!shutting_down()&&restart_due(u,u->result)){
		u->restarting=true;
		timer_arm_in(&u->restart_timer,u->restart_delay);
	}else{
		u->wanted=false;
		/*
		 * What requires it cannot go on without it once it failed. One that
		 * ended well by itself, as a timer with no time left, leaves them
		 * be; a stop asked for took them down with it already.
		 */
		n=u->result==RES_FAILED?unit_deps(u,DEP_REQUIRES,true,others,DEPS_MAX):0;
		for(size_t i=0;i<n&&i<DEPS_MAX;i++)
			if(others[i]->status==STAT_STARTING||unit_active(others[i]))mark_stop(others[i],0,0);
	}
	if(!u->loaded){
		forget(u);
		return;
	}
	unit_dispatch();
}

static void restart_fire(mgr_timer*t){
	unit*u=t->ctx;
	if(!u->restarting)return;
	u->restarting=false;
	mgr_log(LOG_INFO,"%s: restarting",u->name);
	mark_start(u,0);
	unit_dispatch();
}

static void timeout_fire(mgr_timer*t){
	unit*u=t->ctx;
	if(u->status==STAT_STARTING){
		unit_set_reason(u,"it did not start within %llu ms",(unsigned long long)u->timeout_start);
		u->failing=true;
		set_status(u,STAT_STOPPING);
		if(u->ops->stop)u->ops->stop(u);
		else unit_set_stopped(u,RES_FAILED,NULL);
	}else if(unit_active(u)){
		unit_set_reason(u,"it ran for its %llu ms",(unsigned long long)u->timeout_running);
		mark_stop(u,0,0);
		unit_dispatch();
	}
}

static void condition_fire(mgr_timer*t){
	unit*u=t->ctx;
	if(u->status==STAT_START_WAITING)unit_dispatch();
}

void unit_init(unit*u){
	unit_timers(u);
	u->loaded=true;
	u->restart_limit=5;
	u->restart_interval=10000;
	u->timeout_start=120000;
	u->timeout_stop=120000;
}

static void free_definition(unit*u){
	if(u->ops&&u->ops->free)u->ops->free(u);
	free(u->description);
	free(u->source);
	strv_free(u->cond_path_exists);
	strv_free(u->cond_path_not_exists);
	strv_free(u->cond_char_device);
	strv_free(u->cond_directory);
	strv_free(u->install_wanted_by);
	strv_free(u->install_required_by);
}

void unit_free(unit*u){
	if(!u)return;
	timer_cancel(&u->restart_timer);
	timer_cancel(&u->timeout_timer);
	timer_cancel(&u->condition_timer);
	free_definition(u);
	if(u->pending)unit_free(u->pending);
	free(u->reason);
	free(u->name);
	free(u);
}

static void forget(unit*u){
	mgr_log(LOG_INFO,"%s: gone from the unit files",u->name);
	list_queue_remove(&units,&u->node);
	unit_free(u);
	unit_dispatch();
}

void unit_apply_pending(unit*u){
	unit*fresh=u->pending;
	u->pending=NULL;
	if(!fresh)return;
	free_definition(u);
	// what is defined moves over; what it is doing stays
	u->ops=fresh->ops;
	u->description=fresh->description;
	u->source=fresh->source;
	u->restart=fresh->restart;
	u->restart_limit=fresh->restart_limit;
	u->restart_interval=fresh->restart_interval;
	u->restart_delay=fresh->restart_delay;
	u->timeout_start=fresh->timeout_start;
	u->timeout_stop=fresh->timeout_stop;
	u->timeout_running=fresh->timeout_running;
	u->cond_path_exists=fresh->cond_path_exists;
	u->cond_path_not_exists=fresh->cond_path_not_exists;
	u->cond_char_device=fresh->cond_char_device;
	u->cond_directory=fresh->cond_directory;
	u->condition_retry=fresh->condition_retry;
	u->install_wanted_by=fresh->install_wanted_by;
	u->install_required_by=fresh->install_required_by;
	u->data=fresh->data;
	// the definition is u's now: free only the shell
	free(fresh->name);
	free(fresh->reason);
	free(fresh);
}
