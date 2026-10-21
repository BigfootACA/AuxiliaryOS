/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The tree of control groups and which task is in which
 *
 * Only tasks of a process started by fork are counted: kernel tasks and
 * the processes the kernel starts itself are in the root until they are
 * moved, and counted from then on.
 */
#include"cgroup-private.h"
#include<kernel/task/signal.h>

spinlock cgroup_lock=spinlock_initiator;
cgroup cgroup_root={.refs=1,.children=list_queue_initiator,.id=1,.name=""};
wait_queue cgroup_events_wait=wait_queue_initiator("cgroup-events");
static uint64_t cgroup_next_id=2;

static cgroup*of_locked(const task*t){
	return t->cgroup?:&cgroup_root;
}

cgroup*cgroup_get_locked(cgroup*cg){
	cg->refs++;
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

void cgroup_task_fork(task*child,task*parent,cgroup_forked*seen){
	cgroup*cg;
	bool changed;
	spinlock_lock(&cgroup_lock);
	cg=parent?of_locked(parent):&cgroup_root;
	child->cgroup=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	child->cgroup_live=true;
	changed=account_locked(cg,1);
	seen->cg=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	seen->kills=kills_locked(cg);
	seen->killing=killing_locked(cg);
	spinlock_unlock(&cgroup_lock);
	if(changed)wait_queue_wake_all(&cgroup_events_wait);
}

void cgroup_forked_release(cgroup_forked*seen){
	cgroup_put(seen->cg);
	seen->cg=NULL;
}

void cgroup_task_started(task*child,task*parent,cgroup_forked*seen){
	cgroup*old=NULL,*to,*was=seen->cg?:&cgroup_root;
	bool kill,changed=false;
	spinlock_lock(&cgroup_lock);
	/*
	 * Against the group it was forked in, whatever moved it since: a kill
	 * going on then may have walked the tasks before it was one of them,
	 * and one begun since did too.
	 */
	kill=seen->killing||kills_locked(was)!=seen->kills||killing_locked(was);
	// a thread goes where the rest of its process went while it was made
	if(parent&&child->tgid==parent->tgid&&child->cgroup_live&&(to=of_locked(parent))!=of_locked(child)){
		changed|=account_locked(of_locked(child),-1);
		changed|=account_locked(to,1);
		old=child->cgroup;
		child->cgroup=to==&cgroup_root?NULL:cgroup_get_locked(to);
	}
	// and one going on where it is now, which may have walked past it as well
	kill|=killing_locked(of_locked(child));
	spinlock_unlock(&cgroup_lock);
	cgroup_put(old);
	cgroup_put(seen->cg);
	seen->cg=NULL;
	if(changed)wait_queue_wake_all(&cgroup_events_wait);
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
	if(changed)wait_queue_wake_all(&cgroup_events_wait);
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

int cgroup_mkdir(cgroup*parent,const char*name,cgroup**out){
	cgroup*cg;
	*out=NULL;
	if(!name[0]||strlen(name)>=FILE_NAME_MAX||strchr(name,'/'))return EINVAL;
	if(!(cg=zalloc(sizeof(*cg))))return ENOMEM;
	cg->children=list_queue_initiator;
	strlcpy(cg->name,name,sizeof(cg->name));
	spinlock_lock(&cgroup_lock);
	if(parent->removed||cgroup_child_locked(parent,name)){
		spinlock_unlock(&cgroup_lock);
		free(cg);
		return parent->removed?ENOENT:EEXIST;
	}
	cg->id=cgroup_next_id++;
	// one for the tree, one for the caller's handle
	cg->refs=2;
	cg->parent=cgroup_get_locked(parent);
	list_queue_push(&parent->children,&cg->sibling);
	spinlock_unlock(&cgroup_lock);
	*out=cg;
	return 0;
}

int cgroup_rmdir(cgroup*cg){
	int r=0;
	if(cg==&cgroup_root)return EBUSY;
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(cg->children.count||cg->populated)r=EBUSY;
	else{
		list_queue_remove(&cg->parent->children,&cg->sibling);
		cg->removed=true;
	}
	spinlock_unlock(&cgroup_lock);
	// the tree's reference
	if(!r)cgroup_put(cg);
	return r;
}

// tasks referenced: those of process pid, or only the thread pid, or every one in cg and below
static size_t collect(pid_t pid,bool thread,cgroup*below,task***out){
	size_t n=0,cap=0;
	task**tasks=NULL;
	list*l;
	*out=NULL;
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
		if(!(tasks=malloc(cap*sizeof(*tasks))))return 0;
	}
	*out=tasks;
	return n;
}

int cgroup_attach(cgroup*cg,pid_t pid,bool thread){
	task**tasks,*cur=task_current();
	cgroup**old=NULL;
	bool changed=false;
	size_t n;
	int r=0;
	if(pid<=0)return ESRCH;
	if(!(n=collect(pid,thread,NULL,&tasks))){
		free(tasks);
		return ESRCH;
	}
	// a process moves only as one may signal it
	for(size_t i=0;i<n&&!r;i++)if(!signal_may_send(cur,tasks[i],0))r=EPERM;
	// the groups the tasks leave, let go of with the lock dropped
	if(!r&&!(old=zalloc(n*sizeof(*old))))r=ENOMEM;
	spinlock_lock(&cgroup_lock);
	if(!r&&cg->removed)r=ENOENT;
	for(size_t i=0;i<n&&!r;i++){
		task*t=tasks[i];
		cgroup*from=of_locked(t);
		if(t->cgroup_exited||from==cg)continue;
		if(t->cgroup_live)changed|=account_locked(from,-1);
		changed|=account_locked(cg,1);
		t->cgroup_live=true;
		old[i]=t->cgroup;
		t->cgroup=cg==&cgroup_root?NULL:cgroup_get_locked(cg);
	}
	spinlock_unlock(&cgroup_lock);
	for(size_t i=0;i<n;i++){
		if(old)cgroup_put(old[i]);
		task_put(tasks[i]);
	}
	free(old);
	free(tasks);
	if(changed)wait_queue_wake_all(&cgroup_events_wait);
	return r;
}

int cgroup_kill(cgroup*cg){
	task**tasks;
	size_t n;
	// told first: a child forked from here on, which the walk may miss, kills itself
	spinlock_lock(&cgroup_lock);
	cg->kills++;
	cg->killing++;
	spinlock_unlock(&cgroup_lock);
	n=collect(0,false,cg,&tasks);
	for(size_t i=0;i<n;i++){
		// init is never killed this way
		if(tasks[i]->tgid!=1)(void)signal_send(tasks[i],SIGKILL,SI_KERNEL,0);
		task_put(tasks[i]);
	}
	free(tasks);
	spinlock_lock(&cgroup_lock);
	cg->killing--;
	spinlock_unlock(&cgroup_lock);
	return 0;
}

size_t cgroup_list(cgroup*cg,bool threads,pid_t*out,size_t cap,size_t*count){
	size_t n=0,all=0;
	list*l;
	spinlock_lock(&cgroup_lock);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||t->cgroup_exited||of_locked(t)!=cg)continue;
		if(!threads&&t->pid!=t->tgid)continue;
		// the root has kernel tasks too, which no process id names
		if(!t->signals)continue;
		if(n<cap)out[n++]=t->pid;
		all++;
	}while((l=list_next(l)));
	sched_lock_release();
	spinlock_unlock(&cgroup_lock);
	*count=all;
	return n;
}

int cgroup_path(cgroup*cg,char*buf,size_t len){
	const char*names[64];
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

int cgroup_task_path(task*t,char*buf,size_t len){
	cgroup*cg;
	int r;
	spinlock_lock(&cgroup_lock);
	cg=cgroup_get_locked(of_locked(t));
	spinlock_unlock(&cgroup_lock);
	r=cgroup_path(cg,buf,len);
	cgroup_put(cg);
	return r;
}
