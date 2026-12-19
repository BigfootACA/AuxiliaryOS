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
// the unit alone, not what requires it: a run-once service run again leaves those be
#define FLAG_ALONE 0x2
// the least time before a restart, whatever the unit says: one failing at once is not run in a spin
#define RESTART_DELAY_MIN 100

static const char*const type_names[UNIT_TYPES]={
	[UNIT_GATE]="gate",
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

/* ------------------------------------------------------------------ index */

/*
 * Units by name, open addressed, and each unit's dependencies as arrays
 * of units, so that finding one, or whom one waits on, does not walk
 * every unit and every dependency there is. Built when first needed after
 * units or dependencies changed; between, nothing frees a unit, so a walk
 * over a unit's links is never pulled from under it.
 */
static unit**by_name;
static size_t by_name_cap;
static bool index_dirty=true;

void unit_index_invalidate(void){
	index_dirty=true;
}

/*
 * While held, a new form put in place leaves the index as it is, for the
 * one who holds it to make dirty once at the end: a reload putting
 * hundreds in place would else have it built again for each.
 */
static bool index_held;

void unit_index_hold(bool hold){
	index_held=hold;
}

static size_t name_hash(const char*s){
	size_t h=5381;
	while(*s)h=h*33^(unsigned char)*s++;
	return h;
}

static unit*find_built(const char*name){
	if(!by_name_cap)return NULL;
	for(size_t i=name_hash(name)&(by_name_cap-1);by_name[i];i=(i+1)&(by_name_cap-1))
		if(!strcmp(by_name[i]->name,name))return by_name[i];
	return NULL;
}

unit*unit_lookup_stale(const char*name){
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(strcmp(u->name,name))continue;
		return u;
	}
	return NULL;
}

static bool link_add(unit*u,int kind,int dir,unit*other){
	if(u->links[kind][dir].n==u->links[kind][dir].cap){
		size_t cap=u->links[kind][dir].cap?u->links[kind][dir].cap*2:4;
		unit**v=realloc(u->links[kind][dir].v,cap*sizeof(*v));
		if(!v)return false;
		u->links[kind][dir].v=v;
		u->links[kind][dir].cap=cap;
	}
	u->links[kind][dir].v[u->links[kind][dir].n++]=other;
	return true;
}

static void unit_links_free(unit*u){
	for(int k=0;k<DEP_KINDS;k++)for(int d=0;d<2;d++){
		free(u->links[k][d].v);
		u->links[k][d].v=NULL;
		u->links[k][d].n=u->links[k][d].cap=0;
	}
}

// false when out of memory, the index then left to be built again next time
static bool index_build(void){
	size_t cap=16;
	unit**table;
	/*
	 * Emptied before anything can fail: links may name units freed since,
	 * and missing names deps freed since, and a build that fails must not
	 * leave those to be read. Nothing waits on what the links say while
	 * the index is dirty, see try_start.
	 */
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		for(int k=0;k<DEP_KINDS;k++)for(int d=0;d<2;d++)u->links[k][d].n=0;
		u->missing=NULL;
	}
	while(cap<units.count*2)cap*=2;
	if(!(table=calloc(cap,sizeof(*table))))return false;
	free(by_name);
	by_name=table;
	by_name_cap=cap;
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		size_t i=name_hash(u->name)&(cap-1);
		while(by_name[i])i=(i+1)&(cap-1);
		by_name[i]=u;
	}
	for(list*l=deps.head;l;l=list_next(l)){
		dep*d=container_of(l,dep,node);
		unit*from=find_built(d->from),*to;
		if(!from)continue;
		if(!(to=find_built(d->to))){
			if(d->kind==DEP_REQUIRES&&!from->missing)from->missing=d->to;
			continue;
		}
		if(from==to)continue;
		if(!link_add(from,d->kind,0,to)||!link_add(to,d->kind,1,from))return false;
	}
	/*
	 * A socket's service comes after it, whatever the files say: started
	 * first, it would find nothing to listen on handed to it, and the socket
	 * up after it would not listen while it runs. Stopping, the socket waits
	 * for it, so what it was handed stays open until it is gone.
	 */
	for(list*l=units.head;l;l=list_next(l)){
		unit*sock=container_of(l,unit,node),*svc;
		const char*target=socket_target(sock);
		if(!target||!(svc=find_built(target))||svc==sock)continue;
		if(!link_add(svc,DEP_AFTER,0,sock)||!link_add(sock,DEP_AFTER,1,svc))return false;
	}
	index_dirty=false;
	return true;
}

static void index_ensure(void){
	if(index_dirty&&!index_build())mgr_log(LOG_ERR,"out of memory for the index of units");
}

unit*unit_find(const char*name){
	index_ensure();
	if(!index_dirty)return find_built(name);
	// no index for want of memory: the long way
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(!strcmp(u->name,name))return u;
	}
	return NULL;
}

// whom u names in deps of kind, or with reverse who names it, as an array and its length
#define LINKS(u,kind,reverse) (index_ensure(),(u)->links[kind][(reverse)?1:0])

bool unit_active(const unit*u){
	return u->status==STAT_RUNNING||u->status==STAT_STARTED;
}

bool unit_inactive(const unit*u){
	return u->status==STAT_STOPPED;
}

size_t unit_deps(const unit*u,dep_kind kind,bool reverse,unit**out,size_t cap){
	size_t n=LINKS(u,kind,reverse).n;
	for(size_t i=0;i<n&&i<cap;i++)out[i]=LINKS(u,kind,reverse).v[i];
	return n;
}

unit*unit_dep_at(const unit*u,dep_kind kind,bool reverse,size_t index){
	return index<LINKS(u,kind,reverse).n?
		LINKS(u,kind,reverse).v[index]:NULL;
}

/*
 * For each unit other that u names in deps of kind, or that names u with
 * reverse. Two loops: a break in the body only ends the inner one, so a
 * body leaves with return.
 */
#define FOR_LINKS(other,u,kind,reverse) \
	for(size_t _i=0,_n=LINKS(u,kind,reverse).n;_i<_n;_i++) \
		for(unit*other=(u)->links[kind][(reverse)?1:0].v[_i];other;other=NULL)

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
	bool was_active=unit_active(u),up,down;
	if(u->status==status)return;
	mgr_log(LOG_DEBUG,"%s: %s -> %s",u->name,unit_status_name(u->status),unit_status_name(status));
	u->status=status;
	u->since=now_ms();
	up=!was_active&&unit_active(u);
	down=status==STAT_STOPPED;
	if(up)u->active_enter=u->since;
	if(down)u->inactive_enter=u->since;
	// a ring it was found in is a thing of the status it left
	u->scc=0;
	/*
	 * Its sockets listen again once it is down, however it got there, or
	 * done if it runs once; and timers that count from it going up or down
	 * look again at when they are due.
	 */
	if(up||down||(status==STAT_STARTED&&u->type==UNIT_SERVICE))for(list*l=units.head,*next;l;l=next){
		unit*o=container_of(l,unit,node);
		const char*target;
		next=list_next(l);
		if((status==STAT_STOPPED||status==STAT_STARTED)&&u->type==UNIT_SERVICE&&(target=socket_target(o))&&!strcmp(target,u->name))
			socket_service_stopped(o);
		if((up||down)&&(target=timer_target(o))&&!strcmp(target,u->name))timer_target_changed(o);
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

static void mark_start(unit*u,unsigned depth,unit_start_origin origin);

// the unit whose start is being asked for, and what it failed with
static unit*starting;
static int starting_error;

// each mark_start or mark_stop from outside is a walk of its own
static unsigned walk_serial;

static void walk_begin(unsigned depth){
	if(!depth&&!++walk_serial)walk_serial=1;
}

static void mark_stop(unit*u,unsigned flags,unsigned depth,unit_start_origin origin){
	if(depth>64)return;
	walk_begin(depth);
	/*
	 * Reached again the same way in the same walk, by another path of
	 * requirers, it was marked already and so was all that requires it:
	 * walking them again for each path makes a walk as long as there are
	 * paths, which grows with each level of them. Not so once mark_start
	 * took it back meanwhile, nor when this visit reaches further.
	 */
	if(u->stop_walk==walk_serial&&u->stop_flags==flags&&u->stop_depth<=depth)return;
	u->stop_walk=walk_serial;
	u->stop_flags=flags;
	u->stop_depth=depth;
	/*
	 * Waiting to start, or down, a restart has nothing to stop: it goes on
	 * waiting, or comes back as its restart policy already has it coming.
	 */
	if((flags&FLAG_RESTART)&&(u->status==STAT_START_WAITING||u->status==STAT_STOPPED))return;
	if(!(flags&FLAG_RESTART)){
		u->wanted=false;
		u->stop_asked=true;
	}
	if(u->restarting){
		u->restarting=false;
		timer_cancel(&u->restart_timer);
		// down and no longer coming back: who waits for it to serve hears so now
		if(u->status==STAT_STOPPED&&unit_on_change)unit_on_change(u);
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
			if(flags&FLAG_RESTART){
				u->restart_after_stop=true;
				u->restart_origin=origin;
			}
			set_status(u,STAT_STOP_WAITING);
			break;
		case STAT_STOP_WAITING:
		case STAT_STOPPING:
			// a stop asked for while it stops anyway is no restart; a restart is one
			u->restart_after_stop=(flags&FLAG_RESTART)!=0;
			if(u->restart_after_stop)u->restart_origin=origin;
			/*
			 * A stop still takes down what requires it: run again by itself,
			 * it stopped without them, and they cannot stay up once it is
			 * down for good.
			 */
			if(flags&FLAG_RESTART)return;
			break;
		default:return;
	}
	// what requires it goes down first, and comes back with it on a restart, unless it alone is run again
	if(!(flags&FLAG_ALONE))FOR_LINKS(other,u,DEP_REQUIRES,true)
		if(origin!=UNIT_START_LEASE||!lease_unit_tracked(other))
			mark_stop(other,flags,depth+1,origin);
}

static void mark_start(unit*u,unsigned depth,unit_start_origin origin){
	if(depth>64)return;
	/*
	 * Ending the system, nothing but an action starts, not even as what
	 * another action requires or wants: nothing would stop it again, and
	 * the end would wait on it until its deadline.
	 */
	if(shutting_down()&&u->type!=UNIT_ACTION)return;
	if (origin == UNIT_START_EXTERNAL)
		lease_external_start(u);
	else
		lease_start(u, origin);
	walk_begin(depth);
	u->stop_walk=0;
	u->wanted=true;
	u->stop_asked=false;
	if(u->status==STAT_STOP_WAITING||u->status==STAT_STOPPING){
		// up again once it is down
		u->restart_after_stop=true;
		u->restart_origin=origin;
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
	FOR_LINKS(other,u,DEP_REQUIRES,false)mark_start(other,depth+1,origin);
	FOR_LINKS(other,u,DEP_WANTS,false)mark_start(other,depth+1,origin);
	// a conflict goes, whichever of the two names the other
	FOR_LINKS(other,u,DEP_CONFLICTS,false)mark_stop(other,0,depth+1,UNIT_START_EXTERNAL);
	FOR_LINKS(other,u,DEP_CONFLICTS,true)mark_stop(other,0,depth+1,UNIT_START_EXTERNAL);
}

static int unit_start_internal(unit *u, unit_start_origin origin)
{
	unit*prev=starting;
	int prev_error=starting_error,e;
	if(!u)return ENOENT;
	if(shutting_down()&&u->type!=UNIT_ACTION)return ESHUTDOWN;
	starting=u,starting_error=0;
	mark_start(u,0,origin);
	unit_dispatch();
	e=starting_error;
	starting=prev,starting_error=prev_error;
	return e;
}

int unit_start(unit *u)
{
	return unit_start_internal(u, UNIT_START_EXTERNAL);
}

int unit_start_for_lease(unit *u)
{
	return unit_start_internal(u, UNIT_START_LEASE);
}

int unit_stop(unit*u){
	if(!u)return ENOENT;
	mark_stop(u,0,0,UNIT_START_EXTERNAL);
	unit_dispatch();
	return 0;
}

int unit_stop_for_lease(unit*u){
	if(!u)return ENOENT;
	mark_stop(u,0,0,UNIT_START_LEASE);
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
			// a run-once service that ran runs again, by itself; a group up stays up
			if((go=u->type==UNIT_SERVICE)){
				u->wanted=true;
				mark_stop(u,FLAG_RESTART|FLAG_ALONE,0,UNIT_START_ACTIVATION);
				unit_dispatch();
			}
			break;
		default:
			r=unit_start_internal(u, UNIT_START_ACTIVATION);
	}
	if(started)*started=go&&!r;
	return r;
}

void unit_stop_all(void){
	// marking frees nothing, so the walk is safe; the dispatch after it may
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(u->type!=UNIT_ACTION)mark_stop(u,0,0,UNIT_START_EXTERNAL);
	}
	unit_dispatch();
}

int unit_restart(unit*u){
	if(!u)return ENOENT;
	if(unit_inactive(u)||u->status==STAT_START_WAITING)return unit_start(u);
	/*
	 * One that says how it restarts, up, does that, staying up: unless a
	 * reload has a new form for it, which only a start puts in place, or it
	 * is gone from the files, or the system is going down.
	 */
	if(unit_active(u)&&u->ops->restart&&u->loaded&&!u->pending&&!shutting_down()){
		int r=u->ops->restart(u);
		if(r!=ENOTSUP){
			if(!r)lease_external_start(u);
			return r;
		}
	}
	return unit_cycle(u);
}

static int unit_cycle_internal(unit*u,unit_start_origin origin){
	if(!u)return ENOENT;
	if(origin==UNIT_START_EXTERNAL)lease_external_start(u);
	u->wanted=true;
	mark_stop(u,FLAG_RESTART,0,origin);
	unit_dispatch();
	return 0;
}

int unit_cycle(unit*u){
	return unit_cycle_internal(u,UNIT_START_EXTERNAL);
}

int unit_cycle_for_activation(unit*u){
	return unit_cycle_internal(u,UNIT_START_ACTIVATION);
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

static bool bus_objects_there(char**paths){
	for(size_t i=0;paths&&paths[i];i++)if(!bus_object_exists(paths[i]))return false;
	return true;
}

static bool conditions_hold(unit*u){
	return path_check(u->cond_path_exists,is_there)&&path_check(u->cond_path_not_exists,not_there)&&
		path_check(u->cond_char_device,is_char)&&path_check(u->cond_directory,is_dir)&&
		bus_objects_there(u->cond_bus_object);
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
 * Units that wait on each other, through what they require or come after
 * when starting, or what requires them or comes after them when stopping,
 * would never move. Once a pass over the units moves none, the rings
 * among those waiting are found, as the strongly connected components of
 * who waits on whom, and one more pass lets each unit in a ring go on
 * without waiting for the others in it. Nothing else waits less.
 */
static bool breaking;
static unsigned ring_ids;

// the units u, waiting in s, waits on: what it requires and comes after, starting, or the reverse
static size_t waits_count(const unit*u,unit_status s){
	int dir=s==STAT_START_WAITING?0:1;
	return u->links[DEP_REQUIRES][dir].n+u->links[DEP_AFTER][dir].n;
}

static unit*waits_at(const unit*u,unit_status s,size_t i){
	int dir=s==STAT_START_WAITING?0:1;
	size_t n=u->links[DEP_REQUIRES][dir].n;
	return i<n?u->links[DEP_REQUIRES][dir].v[i]:u->links[DEP_AFTER][dir].v[i-n];
}

// Tarjan's, without recursion: every unit waiting in s gets its ring, 0 for none; true when there is one
static bool find_rings(unit_status s){
	size_t n=units.count,sp=0,cp=0;
	unit**stack=malloc(n*sizeof(*stack)),**call=malloc(n*sizeof(*call));
	size_t*at=malloc(n*sizeof(*at));
	unsigned index=0;
	bool any=false;
	index_ensure();
	if(!stack||!call||!at||index_dirty){
		free(stack);
		free(call);
		free(at);
		return false;
	}
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(u->status!=s)continue;
		u->scc=u->scc_index=u->scc_low=0;
		u->scc_on=false;
	}
	for(list*l=units.head;l;l=list_next(l)){
		unit*root=container_of(l,unit,node);
		if(root->status!=s||root->scc_index)continue;
		root->scc_index=root->scc_low=++index;
		root->scc_on=true;
		stack[sp++]=root;
		call[cp]=root;
		at[cp++]=0;
		while(cp){
			unit*v=call[cp-1];
			if(at[cp-1]<waits_count(v,s)){
				unit*w=waits_at(v,s,at[cp-1]++);
				if(w->status!=s)continue;
				if(!w->scc_index){
					w->scc_index=w->scc_low=++index;
					w->scc_on=true;
					stack[sp++]=w;
					call[cp]=w;
					at[cp++]=0;
				}else if(w->scc_on&&w->scc_index<v->scc_low)v->scc_low=w->scc_index;
				continue;
			}
			// all v waits on seen: back to who waits on v
			if(--cp&&v->scc_low<call[cp-1]->scc_low)call[cp-1]->scc_low=v->scc_low;
			if(v->scc_low==v->scc_index){
				unsigned id=++ring_ids?:++ring_ids;
				size_t size=0;
				unit*w;
				do{
					w=stack[--sp];
					w->scc_on=false;
					w->scc=id;
					size++;
				}while(w!=v);
				// one alone waits in no ring
				if(size==1)v->scc=0;
				else any=true;
			}
		}
	}
	free(stack);
	free(call);
	free(at);
	return any;
}

// u need not wait on other, which waits on it in a ring, in a pass letting rings go
// the last of a ring u was let past in the check of it under way, for when it moves
static const unit*ring_passed;

static bool ring_goes(const unit*u,const unit*other){
	if(!breaking||!u->scc||u->scc!=other->scc)return false;
	ring_passed=other;
	return true;
}

// said once u does move, not each time it is looked at and something else holds it
static void ring_said(const unit*u){
	if(ring_passed)mgr_log(LOG_WARN,"%s and %s wait on each other: %s goes on without",u->name,ring_passed->name,u->name);
	ring_passed=NULL;
}

static bool stopping(const unit*u){
	return u->status==STAT_STOP_WAITING||u->status==STAT_STOPPING;
}

// true when it moved
static bool try_start(unit*u){
	index_ensure();
	ring_passed=NULL;
	// whom it waits on is not known for want of memory: it waits, rather than start before them
	if(index_dirty)return false;
	if(u->missing){
		unit_set_reason(u,"requires %s, which there is not",u->missing);
		unit_set_stopped(u,RES_FAILED,NULL);
		return true;
	}
	FOR_LINKS(other,u,DEP_REQUIRES,false){
		int s=required_state(other);
		if(s<0){
			unit_set_reason(u,"requires %s, which %s",other->name,other->result==RES_FAILED?"failed":"is not up");
			unit_set_stopped(u,RES_FAILED,NULL);
			return true;
		}
		if(!s&&!(other->status==STAT_START_WAITING&&ring_goes(u,other)))return false;
	}
	FOR_LINKS(other,u,DEP_AFTER,false)
		if(other->status==STAT_STARTING||(other->status==STAT_START_WAITING&&!ring_goes(u,other)))return false;
	// what it conflicts with is all the way down first, whichever names the other
	FOR_LINKS(other,u,DEP_CONFLICTS,false)if(stopping(other))return false;
	FOR_LINKS(other,u,DEP_CONFLICTS,true)if(stopping(other))return false;
	if(!conditions_hold(u)){
		if(u->condition_retry){
			if(!u->condition_timer.armed)timer_arm_in(&u->condition_timer,u->condition_retry);
			return false;
		}
		if(u->condition_block_event)return false;
		unit_set_reason(u,"its conditions do not hold");
		unit_set_stopped(u,RES_SKIPPED,NULL);
		return true;
	}
	timer_cancel(&u->condition_timer);
	ring_said(u);
	set_status(u,STAT_STARTING);
	if(u->timeout_start)timer_arm_in(&u->timeout_timer,u->timeout_start);
	{
		int e=u->ops->start?u->ops->start(u):0;
		if(e){
			if(u->status==STAT_STARTING){
				if(!u->reason)unit_set_reason(u,"it could not be started");
				unit_set_stopped(u,RES_FAILED,NULL);
			}
			// what it failed with is told to whoever asked for it to start
			if(u==starting)starting_error=e;
		}
	}
	return true;
}

static bool try_stop(unit*u){
	index_ensure();
	ring_passed=NULL;
	if(index_dirty)return false;
	// what requires it, or was started after it, stops before it
	FOR_LINKS(other,u,DEP_REQUIRES,true)
		if(other->status==STAT_STOPPING||(other->status==STAT_STOP_WAITING&&!ring_goes(u,other)))return false;
	FOR_LINKS(other,u,DEP_AFTER,true)
		if(other->status==STAT_STOPPING||(other->status==STAT_STOP_WAITING&&!ring_goes(u,other)))return false;
	ring_said(u);
	timer_cancel(&u->timeout_timer);
	set_status(u,STAT_STOPPING);
	if(u->ops->stop)u->ops->stop(u);
	else unit_set_stopped(u,RES_SUCCESS,NULL);
	return true;
}

static bool dispatching,again;

// every unit looked at once: again is set when one moved
static void dispatch_pass(void){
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
}

void unit_dispatch(void){
	// re-entered from a unit's start or stop: the running pass goes round again
	if(dispatching){
		again=true;
		return;
	}
	dispatching=true;
	do{
		again=false;
		dispatch_pass();
		// stuck: units waiting in rings go on without each other, once
		if(!again&&(find_rings(STAT_START_WAITING)|find_rings(STAT_STOP_WAITING))){
			breaking=true;
			dispatch_pass();
			breaking=false;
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
	bool failing=u->failing,again_start=u->restart_after_stop,restart;
	unit_start_origin origin=u->restart_origin;
	if(u->status==STAT_STOPPED&&result==RES_NONE)return;
	timer_cancel(&u->timeout_timer);
	if(reason)unit_set_reason(u,"%s",reason);
	u->failing=false;
	u->result=failing?RES_FAILED:result;
	/*
	 * Whether it comes back is settled before anyone hears it is down, so
	 * that one waiting for it to serve, as a bus activation, sees it is
	 * on its way back rather than gone: restart_after_stop for a start
	 * asked for meanwhile, restarting for its restart policy.
	 */
	again_start=again_start&&u->loaded&&!shutting_down();
	/*
	 * One that never began, as what it requires failed or its conditions
	 * do not hold, is no run that ended: its restart policy is not for it,
	 * as systemd's Restart= is not, and starting it again and again would
	 * only start what it requires again with it, its own reason lost.
	 */
	restart=!again_start&&u->status!=STAT_START_WAITING&&u->wanted&&u->loaded&&
		!shutting_down()&&restart_due(u,u->result);
	u->restart_after_stop=again_start;
	u->restarting=restart;
	// and that, coming back by neither, it is no longer wanted
	if(!again_start&&!restart)u->wanted=false;
	set_status(u,STAT_STOPPED);
	if(u->result==RES_FAILED)mgr_log(LOG_WARN,"%s: failed%s%s",u->name,u->reason?": ":"",u->reason?:"");
	else mgr_log(LOG_INFO,"%s: stopped",u->name);
	u->restart_after_stop=false;
	// a reload kept its new form for when it is down: whatever comes next is in it
	if(u->loaded&&u->pending)unit_apply_pending(u);
	if(again_start){
		mark_start(u,0,origin);
		unit_dispatch();
		return;
	}
	if(restart)timer_arm_in(&u->restart_timer,u->restart_delay>RESTART_DELAY_MIN?u->restart_delay:RESTART_DELAY_MIN);
	else{
		/*
		 * What requires it cannot go on without it once it failed. One that
		 * ended well by itself, as a timer with no time left, leaves them
		 * be; a stop asked for took them down with it already.
		 */
		if(u->result==RES_FAILED)FOR_LINKS(other,u,DEP_REQUIRES,true)
			if(other->status==STAT_STARTING||unit_active(other))
				mark_stop(other,0,0,UNIT_START_EXTERNAL);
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
	mark_start(u,0,UNIT_START_RESTART);
	unit_dispatch();
}

static void timeout_fire(mgr_timer*t){
	unit*u=t->ctx;
	if(u->status==STAT_STARTING){
		if(u->ops->timeout){
			u->ops->timeout(u);
			return;
		}
		unit_set_reason(u,"it did not start within %llu ms",(unsigned long long)u->timeout_start);
		u->failing=true;
		set_status(u,STAT_STOPPING);
		if(u->ops->stop)u->ops->stop(u);
		else unit_set_stopped(u,RES_FAILED,NULL);
	}else if(unit_active(u)){
		unit_set_reason(u,"it ran for its %llu ms",(unsigned long long)u->timeout_running);
		mark_stop(u,0,0,UNIT_START_EXTERNAL);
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
	strv_free(u->cond_bus_object);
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
	unit_links_free(u);
	free(u->reason);
	free(u->name);
	free(u);
}

static void forget(unit*u){
	mgr_log(LOG_INFO,"%s: gone from the unit files",u->name);
	list_queue_remove(&units,&u->node);
	// others' links name it still
	unit_index_invalidate();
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
	u->cond_bus_object=fresh->cond_bus_object;
	u->condition_retry=fresh->condition_retry;
	u->install_wanted_by=fresh->install_wanted_by;
	u->install_required_by=fresh->install_required_by;
	u->data=fresh->data;
	// what the index makes of the definition, as a socket's service coming after it, is made again
	if(!index_held)unit_index_invalidate();
	// the definition is u's now: free only the shell
	free(fresh->name);
	free(fresh->reason);
	free(fresh);
}
