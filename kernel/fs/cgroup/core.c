/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The tree of control groups and which task is in which
 *
 * Only tasks of a process started by fork are counted: kernel tasks and
 * the processes the kernel starts itself are in the root until they are
 * moved, and counted from then on, unless it starts them in a group.
 */
#include"cgroup-private.h"
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/cgroup.h>
#include<kernel/ns/capable.h>
#include<kernel/task/signal.h>
#include"../../task/signal/signal-group.h"
#include<kernel/security/security.h>
#include<kernel/mm/swap.h>
#include<kernel/task/wait-event.h>

spinlock cgroup_lock=spinlock_initiator;
cgroup cgroup_root={
	.refs=1,.children=list_queue_initiator,.id=1,.memory_max=SIZE_MAX,.name="",
	.memory_max_lock=mutex_initiator("cgroup-memory-max"),
};
wait_queue cgroup_events_wait=wait_queue_initiator("cgroup-events");
static uint64_t cgroup_next_id=2;

static void cgroup_cred(const perm_cred*source,perm_cred*dest){
	if(source)*dest=*source;
	else perm_cred_current(dest);
}

static bool cgroup_admin(const perm_cred*cred){
	return perm_cred_capable(cred,NS_CAP_SYS_ADMIN);
}

static cgroup*of_locked(const task*t){
	return t->cgroup?:&cgroup_root;
}

cgroup*cgroup_get_locked(cgroup*cg){
	if(cg&&cg!=&cgroup_root)cg->refs++;
	return cg;
}

void cgroup_put(cgroup*cg){
	while(cg&&cg!=&cgroup_root){
		cgroup*parent=NULL;
		spinlock_lock(&cgroup_lock);
		if(!--cg->refs)parent=cg->parent;
		spinlock_unlock(&cgroup_lock);
		if(!parent)return;
		// out of the tree already, rmdir having taken it out
		free(cg);
		cg=parent;
	}
}

/*
 * Count delta live tasks into cg and up the tree, cgroup_lock held: true
 * when some group went from or to empty, which pollers have to hear of.
 */
static bool account_locked(cgroup*cg,long delta){
	bool changed=false;
	cg->tasks+=(size_t)delta;
	for(cgroup*c=cg;c;c=c->parent){
		size_t old=c->populated;
		c->populated+=(size_t)delta;
		if(!old!=!c->populated){
			c->events++;
			changed=true;
		}
	}
	return changed;
}

// the kills begun on cg and above, any of which reaches cg
static uint64_t kills_locked(cgroup*cg){
	uint64_t n=0;
	for(;cg;cg=cg->parent)n+=cg->kills;
	return n;
}

static bool killing_locked(cgroup*cg){
	for(;cg;cg=cg->parent)if(cg->killing)return true;
	return false;
}

static bool fork_locked(task*child,cgroup*cg,cgroup_forked*seen){
	child->cgroup=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	child->cgroup_live=true;
	cpumask_copy(&child->cpuset_cpus,&cg->cpuset_cpus_effective);
	nodemask_copy(&child->mems_allowed,&cg->cpuset_mems_effective);
	seen->cg=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	seen->kills=kills_locked(cg);
	seen->killing=killing_locked(cg);
	return account_locked(cg,1);
}

void cgroup_task_fork(task*child,task*parent,cgroup_forked*seen){
	bool changed;
	spinlock_lock(&cgroup_lock);
	changed=fork_locked(child,parent?of_locked(parent):&cgroup_root,seen);
	spinlock_unlock(&cgroup_lock);
	if(changed){
		wait_queue_wake_all(&cgroup_events_wait);
		cgroup_ipcbus_events();
	}
}

int cgroup_task_fork_into(task*child,cgroup*cg,cgroup_forked*seen){
	bool changed=false;
	int r=0;
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(child->cgroup||child->cgroup_live)r=EBUSY;
	else changed=fork_locked(child,cg,seen);
	spinlock_unlock(&cgroup_lock);
	if(changed){
		wait_queue_wake_all(&cgroup_events_wait);
		cgroup_ipcbus_events();
	}
	return r;
}

/*
 * Whether t has a SIGKILL waiting: a parent killed while it forked, by a
 * kill that walked its group before the child was in it, and noted the
 * kill as done by the time the fork looked.
 */
static bool kill_pending(task*t){
	bool pending,group_pending;
	signal_state*s;
	uintn_t flags;
	if(!t||!(s=t->signals))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	pending=(s->pending&sigmask(SIGKILL))!=0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	group_pending=signal_group_pending_mask(t->group,sigmask(SIGKILL),0)!=0;
	return pending||group_pending;
}

void cgroup_forked_release(cgroup_forked*seen){
	cgroup_put(seen->cg);
	seen->cg=NULL;
}

void cgroup_task_started(task*child,task*parent,cgroup_forked*seen){
	cgroup*old=NULL,*to,*was=seen->cg?:&cgroup_root;
	// what a parent killed meanwhile made goes with it, as if the fork had failed
	bool kill=kill_pending(parent),changed=false,moved=false;
	spinlock_lock(&cgroup_lock);
	// a thread goes where the rest of its process went while it was made
	if(parent&&child->tgid==parent->tgid&&child->cgroup_live&&(to=of_locked(parent))!=of_locked(child)){
		changed|=account_locked(of_locked(child),-1);
		changed|=account_locked(to,1);
		moved=true;
		old=child->cgroup;
		child->cgroup=to==&cgroup_root?NULL:cgroup_get_locked(to);
	}
	/*
	 * Still in the group it was forked in, against that group: a kill
	 * going on then may have walked the tasks before it was one of them,
	 * and one begun since did too. Moved out of it, a kill there is not
	 * its: one before it went either reached it in the walk, or reached
	 * its parent, still there, whose SIGKILL is seen above.
	 */
	if(of_locked(child)==was)kill|=seen->killing||kills_locked(was)!=seen->kills||killing_locked(was);
	// and one going on where it is now, which may have walked past it as well
	kill|=killing_locked(of_locked(child));
	spinlock_unlock(&cgroup_lock);
	cgroup_put(old);
	cgroup_put(seen->cg);
	seen->cg=NULL;
	if(changed||moved){
		wait_queue_wake_all(&cgroup_events_wait);
		cgroup_ipcbus_events();
	}
	(void)cgroup_cpuset_task_started(child);
	if(kill&&child->tgid!=1)(void)signal_send(child,SIGKILL,SI_KERNEL,0);
}

void cgroup_task_exit(task*t){
	bool changed=false;
	spinlock_lock(&cgroup_lock);
	t->cgroup_exited=true;
	if(t->cgroup_live){
		t->cgroup_live=false;
		changed=account_locked(of_locked(t),-1);
	}
	spinlock_unlock(&cgroup_lock);
	if(changed){
		wait_queue_wake_all(&cgroup_events_wait);
		cgroup_ipcbus_events();
	}
}

void cgroup_task_release(task*t){
	cgroup*cg;
	cgroup_task_exit(t);
	spinlock_lock(&cgroup_lock);
	cg=t->cgroup;
	t->cgroup=NULL;
	spinlock_unlock(&cgroup_lock);
	cgroup_put(cg);
}

cgroup*cgroup_child_locked(cgroup*parent,const char*name){
	for(list*l=parent->children.head;l;l=list_next(l)){
		cgroup*c=container_of(l,cgroup,sibling);
		if(!strcmp(c->name,name))return c;
	}
	return NULL;
}

bool cgroup_system_locked(cgroup*cg){
	for(cgroup*entry=cg;entry&&entry!=&cgroup_root;entry=entry->parent)
		if(entry->parent==&cgroup_root&&!strcmp(entry->name,"system"))return true;
	return false;
}

static bool identity_name(const char*name){
	if(!name||!*name||strlen(name)>=64)return false;
	for(const char*at=name;*at;at++)
		if(*at=='/'||*at=='.'||(unsigned char)*at<0x20||*at==0x7f)return false;
	return true;
}

static size_t identity_path_locked(cgroup*cg,char*path,size_t len){
	const char*names[CGROUP_DEPTH_MAX];
	size_t depth=0,used=0;
	for(;cg&&cg!=&cgroup_root&&depth<ARRAY_SIZE(names);cg=cg->parent)
		names[depth++]=cg->name;
	if(!cg)return 0;
	while(depth--){
		int n=snprintf(path+used,len-used,"/%s",names[depth]);
		if(n<0||(size_t)n>=len-used)return 0;
		used+=(size_t)n;
	}
	if(!used&&len)path[0]='/';
	return used;
}

bool cgroup_matches_unit(cgroup*cg,const char*unit){
	char path[CGROUP_IDENTITY_PATH_MAX],want[CGROUP_IDENTITY_PATH_MAX];
	bool match=false;
	if(!cg||!identity_name(unit)||snprintf(want,sizeof(want),"/system/%s",unit)>=sizeof(want))return false;
	spinlock_lock(&cgroup_lock);
	if(!cg->removed&&identity_path_locked(cg,path,sizeof(path))&&!strcmp(path,want))match=true;
	spinlock_unlock(&cgroup_lock);
	return match;
}

bool cgroup_matches_component(cgroup*cg,const char*unit,const char*component){
	char path[CGROUP_IDENTITY_PATH_MAX],prefix[CGROUP_IDENTITY_PATH_MAX];
	const char*tail,*last;
	bool match=false;
	if(!cg||!identity_name(unit)||!identity_name(component)||
		snprintf(prefix,sizeof(prefix),"/system/%s/",unit)>=sizeof(prefix))return false;
	spinlock_lock(&cgroup_lock);
	if(cg->removed||!identity_path_locked(cg,path,sizeof(path))||
		strncmp(path,prefix,strlen(prefix)))goto out;
	tail=path+strlen(prefix);
	last=strrchr(tail,'/');
	if(!last||last==tail||strcmp(last+1,component))goto out;
	for(const char*at=tail;at<last;){
		const char*end=strchr(at,'/');
		size_t n=end?(size_t)(end-at):(size_t)(last-at);
		if(n==4&&!strncmp(at,"apps",4))goto out;
		if(!end)break;
		at=end+1;
	}
	match=true;
out:
	spinlock_unlock(&cgroup_lock);
	return match;
}

bool cgroup_matches_display_component(cgroup*cg,const char*unit,const char*display,const char*component){
	char path[CGROUP_IDENTITY_PATH_MAX],want[CGROUP_IDENTITY_PATH_MAX];
	bool match=false;
	if(!cg||!identity_name(unit)||!identity_name(display)||!identity_name(component)||
		!strcmp(display,"apps")||!strcmp(component,"apps")||
		snprintf(want,sizeof(want),"/system/%s/%s/%s",unit,display,component)>=sizeof(want))return false;
	spinlock_lock(&cgroup_lock);
	if(!cg->removed&&identity_path_locked(cg,path,sizeof(path))&&!strcmp(path,want))match=true;
	spinlock_unlock(&cgroup_lock);
	return match;
}

bool cgroup_matches_display_app(cgroup*cg,const char*unit,const char*display){
	char path[CGROUP_IDENTITY_PATH_MAX],prefix[CGROUP_IDENTITY_PATH_MAX];
	size_t length;
	bool match=false;
	if(!cg||!identity_name(unit)||!identity_name(display)||
	   snprintf(prefix,sizeof(prefix),"/system/%s/%s/apps/",unit,display)>=
		(int)sizeof(prefix))return false;
	length=strlen(prefix);
	spinlock_lock(&cgroup_lock);
	if(cg->removed||!identity_path_locked(cg,path,sizeof(path))||
	   strncmp(path,prefix,length)||!path[length]||strchr(path+length,'/'))
		goto out;
	for(const char*at=path+length;*at;at++)if(*at<'0'||*at>'9')goto out;
	match=true;
out:
	spinlock_unlock(&cgroup_lock);
	return match;
}

int cgroup_mkdir(cgroup*parent,const char*name,cgroup**out,
	const perm_cred*source){
	size_t depth=0;
	cgroup*cg;
	perm_cred cred;
	bool admin;
	cgroup_cred(source,&cred);
	admin=cgroup_admin(&cred);
	*out=NULL;
	if(!name[0]||strlen(name)>=FILE_NAME_MAX||strchr(name,'/'))return EINVAL;
	// a path goes into lines, as /proc/PID/cgroup's, which a control character would break
	for(const char*c=name;*c;c++)if((unsigned char)*c<0x20||*c==0x7f)return EINVAL;
	if(!(cg=zalloc(sizeof(*cg))))return ENOMEM;
	cg->children=list_queue_initiator;
	mutex_init(&cg->memory_max_lock,"cgroup-memory-max");
	cgroup_init_perms(cg,cred.uid,cred.gid);
	strlcpy(cg->name,name,sizeof(cg->name));
	spinlock_lock(&cgroup_lock);
	cgroup_perm*dir=&parent->perms[CG_DIR];
	if(perm_check(&cred,dir->uid,dir->gid,dir->mode,NULL,
		PERM_WRITE|PERM_EXEC)){
		spinlock_unlock(&cgroup_lock);
		free(cg);
		return EACCES;
	}
	if(!admin&&!parent->perms[CG_DIR].uid&&
		(cgroup_system_locked(parent)||(parent==&cgroup_root&&!strcmp(name,"system")))){
		spinlock_unlock(&cgroup_lock);
		free(cg);
		return EPERM;
	}
	for(cgroup*c=parent;c&&c!=&cgroup_root;c=c->parent)depth++;
	// no deeper than a path is told
	if(depth>=CGROUP_DEPTH_MAX){
		spinlock_unlock(&cgroup_lock);
		free(cg);
		return ENOSPC;
	}
	if(parent->removed||cgroup_child_locked(parent,name)){
		spinlock_unlock(&cgroup_lock);
		free(cg);
		return parent->removed?ENOENT:EEXIST;
	}
	cg->id=cgroup_next_id++;
	cg->memory_max=SIZE_MAX;
	// one for the tree, one for the caller's handle
	cg->refs=2;
	cg->parent=cgroup_get_locked(parent);
	cpumask_copy(&cg->cpuset_cpus_effective,&parent->cpuset_cpus_effective);
	nodemask_copy(&cg->cpuset_mems_effective,&parent->cpuset_mems_effective);
	cg->cpuset_generation=parent->cpuset_generation;
	list_queue_push(&parent->children,&cg->sibling);
	spinlock_unlock(&cgroup_lock);
	*out=cg;
	return 0;
}

int cgroup_rmdir(cgroup*cg,const perm_cred*source){
	int r=0;
	cgroup*parent=NULL;
	perm_cred cred;
	bool admin;
	cgroup_cred(source,&cred);
	admin=cgroup_admin(&cred);
	if(cg==&cgroup_root)return EBUSY;
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(perm_check(&cred,cg->parent->perms[CG_DIR].uid,cg->parent->perms[CG_DIR].gid,
		cg->parent->perms[CG_DIR].mode,NULL,PERM_WRITE|PERM_EXEC))r=EACCES;
	else if(!admin&&!cg->parent->perms[CG_DIR].uid&&cgroup_system_locked(cg))r=EPERM;
	else if(cg->children.count||cg->offline_children||cg->populated)r=EBUSY;
	else{
		parent=cgroup_get_locked(cg->parent);
		parent->offline_children++;
		list_queue_remove(&cg->parent->children,&cg->sibling);
		cg->removed=true;
	}
	spinlock_unlock(&cgroup_lock);
	// the tree's reference
	if(!r){
		cgroup_memory_offline(cg,parent);
		mm_swap_reparent_cgroup(cg,parent);
		mm_file_cache_reparent_cgroup(cg,parent);
		spinlock_lock(&cgroup_lock);
		if(parent->offline_children)parent->offline_children--;
		spinlock_unlock(&cgroup_lock);
		cgroup_put(parent);
		cgroup_put(cg);
	}
	return r;
}

// tasks referenced: those of process pid, or only the thread pid, or every one in cg and below
static size_t collect(pid_t pid,bool thread,cgroup*below,task***out,int*error){
	size_t n=0,cap=0;
	task**tasks=NULL;
	list*l;
	*out=NULL;
	*error=0;
	for(;;){
		size_t want=0;
		spinlock_lock(&cgroup_lock);
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			bool match;
			if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||t->cgroup_exited||!t->signals)continue;
			if(below){
				match=false;
				for(cgroup*c=of_locked(t);c&&!match;c=c->parent)match=c==below;
			}else match=thread?t->pid==pid:t->tgid==pid;
			if(!match)continue;
			if(want<cap&&task_get(t))tasks[want]=t;
			else if(want<cap)continue;
			want++;
		}while((l=list_next(l)));
		sched_lock_release();
		spinlock_unlock(&cgroup_lock);
		if(want<=cap){
			n=want;
			break;
		}
		for(size_t i=0;i<cap;i++)task_put(tasks[i]);
		free(tasks);
		cap=want+8;
		if(!(tasks=malloc(cap*sizeof(*tasks)))){
			// none found is not what this is: nobody may be told there was nothing to do
			*error=ENOMEM;
			return 0;
		}
	}
	*out=tasks;
	return n;
}

// how many times a process is moved again for threads it made meanwhile, before it is left as it is
#define ATTACH_TRIES 8

static bool live_in_locked(const task*t,cgroup*cg);

/*
 * Whether process pid has a running thread outside cg, both locks held:
 * one made after the move collected its threads, and started while the
 * thread that made it was still where it was, so nothing took it along.
 */
static bool strays_locked(pid_t pid,cgroup*cg){
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->tgid==pid&&live_in_locked(t,of_locked(t))&&of_locked(t)!=cg)return true;
	}while((l=list_next(l)));
	return false;
}

static cgroup*common_ancestor(cgroup*first,cgroup*second){
	for(cgroup*left=first;left;left=left->parent)
		for(cgroup*right=second;right;right=right->parent)
			if(left==right)return left;
	return NULL;
}

static int may_attach_locked(cgroup*target,cgroup*source,const perm_cred*cred,bool admin,bool thread){
	cgroup_perm*destination=&target->perms[thread?CG_THREADS:CG_PROCS];
	cgroup*ancestor=common_ancestor(source,target);
	if(!ancestor)return EACCES;
	if(!destination->uid&&!admin)return EPERM;
	if(perm_check(cred,destination->uid,destination->gid,destination->mode,NULL,PERM_WRITE))return EACCES;
	if(admin)return 0;
	cgroup_perm*common=&ancestor->perms[CG_PROCS];
	if(!destination->uid||destination->uid!=common->uid||cred->uid!=destination->uid)return EACCES;
	return perm_check(cred,common->uid,common->gid,common->mode,NULL,PERM_WRITE);
}

int cgroup_attach(cgroup*cg,pid_t pid,bool thread,const perm_cred*source){
	task**tasks,*cur=task_current();
	perm_cred cred;
	bool admin;
	cgroup**old;
	bool population_changed,membership_changed,strays;
	unsigned tries=0;
	size_t n;
	int r;
	cgroup_cred(source,&cred);
	admin=cgroup_admin(&cred);
	if(pid<=0)return ESRCH;
	again:
	old=NULL;
	population_changed=membership_changed=strays=false;
	if(!(n=collect(pid,thread,NULL,&tasks,&r))){
		free(tasks);
		return r?:ESRCH;
	}
	// a process moves only as one may signal it
	for(size_t i=0;i<n&&!r;i++){
		if(!signal_may_send_cred(&cred,tasks[i],0))r=EPERM;
		if(!r)r=security_task_kill(cur,tasks[i],0);
	}
	for(size_t i=0;i<n&&!r;i++)r=security_cgroup_attach(tasks[i],cg);
	// the groups the tasks leave, let go of with the lock dropped
	if(!r&&!(old=zalloc(n*sizeof(*old))))r=ENOMEM;
	spinlock_lock(&cgroup_lock);
	if(!r&&cg->removed)r=ENOENT;
	for(size_t i=0;i<n&&!r;i++)
		if(!tasks[i]->cgroup_exited)r=may_attach_locked(cg,of_locked(tasks[i]),&cred,admin,thread);
	for(size_t i=0;i<n&&!r;i++){
		task*t=tasks[i];
		cgroup*from=of_locked(t);
		if(t->cgroup_exited||from==cg)continue;
		membership_changed=true;
		if(t->cgroup_live)population_changed|=account_locked(from,-1);
		population_changed|=account_locked(cg,1);
		t->cgroup_live=true;
		old[i]=t->cgroup;
		t->cgroup=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	}
	// a process goes whole: a thread it made meanwhile follows, or the move is made again
	if(!r&&!thread){
		sched_lock_acquire();
		strays=strays_locked(pid,cg);
		sched_lock_release();
	}
	spinlock_unlock(&cgroup_lock);
	for(size_t i=0;i<n;i++){
		if(old)cgroup_put(old[i]);
		task_put(tasks[i]);
	}
	free(old);
	free(tasks);
	if(population_changed)wait_queue_wake_all(&cgroup_events_wait);
	/* IPCBus listeners also track membership changes that leave both groups populated. */
	if(population_changed||membership_changed)cgroup_ipcbus_events();
	if(!r)(void)cgroup_cpuset_refresh(cg);
	if(strays&&++tries<ATTACH_TRIES)goto again;
	return r;
}

int cgroup_signal(cgroup*cg,int sig,const perm_cred*source){
	task**tasks;
	task*current=task_current();
	perm_cred cred;
	size_t n;
	int r;
	cgroup_cred(source,&cred);
	if(sig<=0||sig>=NSIG)return EINVAL;
	n=collect(0,false,cg,&tasks,&r);
	for(size_t i=0;i<n&&!r;i++){
		if(!signal_may_send_cred(&cred,tasks[i],sig))r=EPERM;
		if(!r)r=security_task_kill(current,tasks[i],sig);
	}
	for(size_t i=0;i<n;i++){
		if(!r&&tasks[i]->tgid!=1)
			(void)signal_send(tasks[i],sig,SI_USER,0);
		task_put(tasks[i]);
	}
	free(tasks);
	return r;
}

int cgroup_kill(cgroup*cg,const perm_cred*source){
	task**tasks;
	perm_cred cred;
	size_t n;
	int r;
	cgroup_cred(source,&cred);
	(void)cred;
	// told first: a child forked from here on, which the walk may miss, kills itself
	spinlock_lock(&cgroup_lock);
	cg->kills++;
	cg->killing++;
	spinlock_unlock(&cgroup_lock);
	n=collect(0,false,cg,&tasks,&r);
	for(size_t i=0;i<n;i++){
		// init is never killed this way
		if(tasks[i]->tgid!=1)(void)signal_send(tasks[i],SIGKILL,SI_KERNEL,0);
		task_put(tasks[i]);
	}
	free(tasks);
	spinlock_lock(&cgroup_lock);
	cg->killing--;
	spinlock_unlock(&cgroup_lock);
	return r;
}

static bool cgroup_empty(cgroup*cg){
	bool empty;
	spinlock_lock(&cgroup_lock);
	empty=!cg->populated;
	spinlock_unlock(&cgroup_lock);
	return empty;
}

int cgroup_wait_empty(cgroup*cg,uint64_t ms){
	return wait_event_timeout(&cgroup_events_wait,cgroup_empty(cg),ms);
}

// a task that is running in cg, both locks held; the root has kernel tasks too, which no process id names
static bool live_in_locked(const task*t,cgroup*cg){
	return t->state!=TASK_ZOMBIE&&t->state!=TASK_DEAD&&!t->cgroup_exited&&of_locked(t)==cg&&t->signals;
}

/*
 * Whether t stands for its process in cg, both locks held: its leader, or
 * with the leader gone and its other threads still there, the one of them
 * with the lowest id, so that the process is listed once all the same.
 */
static bool stands_for_process_locked(const task*t,cgroup*cg){
	list*l;
	if(t->pid==t->tgid)return true;
	if((l=list_first(sched_tasks)))do{
		container_val(u,l,task,all);
		if(u!=t&&u->tgid==t->tgid&&live_in_locked(u,cg)&&(u->pid==u->tgid||u->pid<t->pid))return false;
	}while((l=list_next(l)));
	return true;
}

size_t cgroup_list(cgroup*cg,bool threads,pid_t*out,size_t cap,size_t*count){
	size_t n=0,all=0;
	list*l;
	spinlock_lock(&cgroup_lock);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(!live_in_locked(t,cg))continue;
		if(!threads&&!stands_for_process_locked(t,cg))continue;
		if(n<cap)out[n++]=threads?t->pid:t->tgid;
		all++;
	}while((l=list_next(l)));
	sched_lock_release();
	spinlock_unlock(&cgroup_lock);
	*count=all;
	return n;
}

int cgroup_path(cgroup*cg,char*buf,size_t len){
	const char*names[CGROUP_DEPTH_MAX];
	size_t depth=0,used=0;
	spinlock_lock(&cgroup_lock);
	for(cgroup*c=cg;c&&c!=&cgroup_root&&depth<ARRAY_SIZE(names);c=c->parent)names[depth++]=c->name;
	if(len)buf[0]=0;
	if(!depth&&len>1)strlcpy(buf,"/",len);
	while(depth--){
		int w=snprintf(buf+used,len-used,"/%s",names[depth]);
		if(w<0||(size_t)w>=len-used){
			spinlock_unlock(&cgroup_lock);
			return ENAMETOOLONG;
		}
		used+=(size_t)w;
	}
	spinlock_unlock(&cgroup_lock);
	return 0;
}

cgroup*cgroup_task_get(task*t){
	cgroup*cg;
	if(!t)return NULL;
	spinlock_lock(&cgroup_lock);
	cg=cgroup_get_locked(of_locked(t));
	spinlock_unlock(&cgroup_lock);
	return cg;
}

bool cgroup_task_in(task*t,cgroup*root){
	bool found=false;
	if(!t||!root)return false;
	spinlock_lock(&cgroup_lock);
	for(cgroup*cg=of_locked(t);cg;cg=cg->parent){
		if(cg==root){
			found=true;
			break;
		}
	}
	spinlock_unlock(&cgroup_lock);
	return found;
}

cgroup*cgroup_current(void){
	return task_current()?cgroup_task_get(task_current()):NULL;
}

cgroup*cgroup_root_get(void){
	spinlock_lock(&cgroup_lock);
	cgroup_get_locked(&cgroup_root);
	spinlock_unlock(&cgroup_lock);
	return &cgroup_root;
}

cgroup*cgroup_get(cgroup*cg){
	if(!cg)return NULL;
	spinlock_lock(&cgroup_lock);
	cgroup_get_locked(cg);
	spinlock_unlock(&cgroup_lock);
	return cg;
}

int cgroup_task_path(task*t,char*buf,size_t len){
	cgroup_namespace*ns;
	nsproxy*proxy,*reader=NULL;
	task*cur=task_current();
	cgroup*root,*cg;
	int r;
	if(!t||!buf||!len)return EINVAL;
	if(cur){
		spinlock_lock(&cur->context_lock);
		proxy=nsproxy_get(cur->nsproxy);
		spinlock_unlock(&cur->context_lock);
	}else proxy=NULL;
	reader=proxy;
	ns=proxy&&proxy->ns[NS_CGROUP]?
		container_of(proxy->ns[NS_CGROUP],cgroup_namespace,ns):NULL;
	root=ns&&ns->root?ns->root:&cgroup_root;
	cg=cgroup_task_get(t);
	r=cgroup_relative_path(root,cg,buf,len);
	cgroup_put(cg);
	nsproxy_put(reader);
	return r;
}
