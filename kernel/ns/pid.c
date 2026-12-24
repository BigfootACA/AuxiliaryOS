/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * PID namespace objects and the numbers a task has in their ancestry.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/pid.h>
#include"../task/task.h"

static pid_namespace pid_initial={
	.ns={.state=NS_LIVE,.refs=1},
	.level=0,
};

static int pid_create(ns_common*parent,ns_common**out){
	pid_namespace*ppns=parent?container_of(parent,pid_namespace,ns):NULL;
	pid_namespace*pns=calloc(1,sizeof(*pns));
	if(!pns)RET(ENOMEM);
	if(ppns&&pid_ns_is_dying(ppns)){
		free(pns);
		RET(EINVAL);
	}
	if(ppns&&ppns->level+1>=PID_NS_MAX){
		free(pns);
		RET(ENOSPC);
	}
	pns->parent=ppns;
	pns->level=pns->parent?pns->parent->level+1:0;
	pns->next_pid=1;
	*out=&pns->ns;
	return 0;
}

static void pid_release(ns_common*common){
	free(container_of(common,pid_namespace,ns));
}

static ns_common*pid_parent(ns_common*ns){
	pid_namespace*pns=container_of(ns,pid_namespace,ns);
	return pns->parent?&pns->parent->ns:NULL;
}

static const ns_ops pid_ops={
	.create=pid_create,
	.release=pid_release,
	.parent=pid_parent,
};

static namespace_type namespace_type_pid={
	.name="pid",
	.clone_flag=CLONE_NEWPID,
	.index=NS_PID,
	.enabled=true,
	.initial=&pid_initial.ns,
	.ops=&pid_ops,
};
REGISTER_NAMESPACE(pid);

pid_namespace*pid_ns_initial(void){ return &pid_initial; }

pid_namespace*pid_ns_active_get(task*t){
	nsproxy*proxy;
	ns_common*ns=NULL;
	if(!t)return NULL;
	proxy=task_nsproxy_get(t);
	if(proxy){
		if(proxy->ns[NS_PID])ns=ns_get(proxy->ns[NS_PID]);
		nsproxy_put(proxy);
	}
	return ns?container_of(ns,pid_namespace,ns):NULL;
}

static task_pid_number*pid_slot(task_pid_number*vec,pid_namespace*ns){
	uint8_t i;
	for(i=0;i<PID_NS_MAX;i++)
		if((pid_namespace*)vec[i].ns==ns)return &vec[i];
	return NULL;
}

uint32_t task_pid_nr(task*t,pid_namespace*ns){
	task_pid_number*s;
	if(!t||!ns)return 0;
	if(ns->level==0)return t->pid>0?(uint32_t)t->pid:0;
	s=pid_slot(t->pid_numbers,ns);
	return s?s->nr:0;
}

uint32_t task_tgid_nr(task*t,pid_namespace*ns){
	task_pid_number*s;
	if(!t||!ns)return 0;
	if(ns->level==0)return t->tgid>0?(uint32_t)t->tgid:0;
	s=pid_slot(t->tgid_numbers,ns);
	return s?s->nr:0;
}

uint32_t task_tgid_nr_ns_common(task*t,ns_common*ns){
	if(!t||!ns)return 0;
	for(uint8_t i=0;i<PID_NS_MAX;i++)
		if(t->tgid_numbers[i].ns==ns)return t->tgid_numbers[i].nr;
	return 0;
}

bool pid_ns_is_descendant(pid_namespace*ns,pid_namespace*ancestor){
	if(!ns||!ancestor||ns->level<ancestor->level)return false;
	while(ns&&ns->level>ancestor->level)ns=ns->parent;
	return ns==ancestor;
}

static int pid_chain(pid_namespace*ns,pid_namespace**chain){
	int n=0;
	while(ns&&n<PID_NS_MAX){chain[n++]=ns;ns=ns->parent;}
	return n;
}

static uint32_t pid_ns_alloc(pid_namespace*ns){
	uint32_t nr;
	if(!ns||ns->level==0||pid_ns_is_dying(ns))return 0;
	nr=__atomic_fetch_add(&ns->next_pid,1,__ATOMIC_RELAXED);
	if(!nr)__atomic_store_n(&ns->next_pid,2,__ATOMIC_RELAXED);
	return nr;
}

bool pid_ns_is_dying(pid_namespace*ns){
	return ns&&__atomic_load_n(&ns->dying,__ATOMIC_ACQUIRE);
}

void pid_ns_set_dying(pid_namespace*ns){
	if(ns)__atomic_store_n(&ns->dying,true,__ATOMIC_RELEASE);
}

int task_pid_ns_assign(task*child,task*parent,uint64_t flags){
	pid_namespace*chain[PID_NS_MAX];
	pid_namespace*active=pid_ns_active_get(child);
	int n,i;
	if(!child)return 0;
	if(!active)return 0;
	n=pid_chain(active,chain);
	if(n<=0){pid_ns_put(active);RET(EINVAL);}
	for(i=0;i<n;i++)if(pid_ns_is_dying(chain[i])){
		pid_ns_put(active);
		RET(EAGAIN);
	}
	memzero(child->pid_numbers,sizeof(child->pid_numbers));
	memzero(child->tgid_numbers,sizeof(child->tgid_numbers));
	for(i=n-1;i>=0;i--){
		pid_namespace*ns=chain[i];
		uint32_t nr;
		if(ns->level==0){
			nr=(uint32_t)child->pid;
			child->tgid_numbers[i].ns=&ns->ns;
			// a thread is not in the process of parent yet
			child->tgid_numbers[i].nr=(uint32_t)((flags&CLONE_THREAD)&&parent?parent->tgid:child->tgid);
		}else{
			nr=pid_ns_alloc(ns);
			if(!nr){
				pid_ns_put(active);
				RET(ENOSPC);
			}
			if((flags&CLONE_THREAD)&&parent){
				uint32_t tgid=task_tgid_nr(parent,ns);
				child->tgid_numbers[i].ns=&ns->ns;
				child->tgid_numbers[i].nr=tgid;
			}else{
				child->tgid_numbers[i].ns=&ns->ns;
				child->tgid_numbers[i].nr=nr;
			}
		}
		child->pid_numbers[i].ns=&ns->ns;
		child->pid_numbers[i].nr=nr;
	}
	for(i=0;i<n;i++)if(pid_ns_is_dying(chain[i])){
		pid_ns_put(active);
		RET(EAGAIN);
	}
	if(parent){
		uint32_t ppid=task_pid_nr(parent,active);
		child->ns_ppid=ppid;
		if(ppid){
			child->ns_pgid=parent->ns_pgid;
			child->ns_sid=parent->ns_sid;
		}else{
			child->ns_pgid=task_tgid_nr(child,active);
			child->ns_sid=child->ns_pgid;
		}
	}else{
		child->ns_ppid=0;
		child->ns_pgid=task_tgid_nr(child,active);
		child->ns_sid=child->ns_pgid;
	}
	pid_ns_put(active);
	return 0;
}

task*task_find_vpid_get(uintn_t nr){
	pid_namespace*active;
	task*found;
	if(!nr||nr>INT32_MAX)return NULL;
	active=pid_ns_active_get(task_current());
	found=task_find_ns_get(active,(uint32_t)nr,true);
	pid_ns_put(active);
	return found;
}

task*task_find_ns_get(pid_namespace*ns,uint32_t nr,bool thread){
	list*l;
	task*found=NULL;
	if(!ns||!nr)return NULL;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		uint32_t value;
		container_val(t,l,task,all);
		value=thread?task_pid_nr(t,ns):task_tgid_nr(t,ns);
		if(value!=nr)continue;
		found=task_get(t);
		break;
	}while((l=list_next(l)));
	sched_lock_release();
	return found;
}
