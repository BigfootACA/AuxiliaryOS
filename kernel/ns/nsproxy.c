/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Namespace bundles and the transactional preparation of a new one.
 *
 * Every task owns a reference.  A bundle is immutable after publication;
 * clone shares it, while unshare and setns build a new array and swap it
 * under the task's context lock only after every namespace was prepared.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/time.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static nsproxy initial_proxy;
static bool initial_ready;
static spinlock initial_lock=spinlock_initiator;

nsproxy*nsproxy_get(nsproxy*proxy){
	if(!proxy)return NULL;
	__atomic_add_fetch(&proxy->refs,1,__ATOMIC_ACQ_REL);
	return proxy;
}

void nsproxy_put(nsproxy*proxy){
	if(!proxy||__atomic_sub_fetch(&proxy->refs,1,__ATOMIC_ACQ_REL))return;
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)ns_put(proxy->ns[i]);
	ns_put(proxy->time_for_children);
	ns_put(proxy->pid_for_children);
	free(proxy);
}

nsproxy*nsproxy_initial(void){
	bool ready;
	spinlock_lock(&initial_lock);
	ready=initial_ready;
	if(!ready){
		ns_core_init();
		for(uint8_t i=0;i<NS_INDEX_MAX;i++)
			initial_proxy.ns[i]=ns_initial(i);
		initial_proxy.time_for_children=ns_initial(NS_TIME);
		initial_proxy.pid_for_children=ns_initial(NS_PID);
		initial_proxy.refs=1;
		initial_ready=true;
	}
	spinlock_unlock(&initial_lock);
	return nsproxy_get(&initial_proxy);
}

int ns_flags_supported(uint64_t flags){
	static const uint32_t flag_by_index[NS_INDEX_MAX]={
		[NS_MNT]=CLONE_NEWNS,[NS_UTS]=CLONE_NEWUTS,
		[NS_IPC]=CLONE_NEWIPC,[NS_PID]=CLONE_NEWPID,
		[NS_USER]=CLONE_NEWUSER,[NS_CGROUP]=CLONE_NEWCGROUP,
		[NS_TIME]=CLONE_NEWTIME,[NS_NET]=CLONE_NEWNET,
	};
	if(flags&~(uint64_t)(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|CLONE_NEWIPC|
		CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME))return EINVAL;
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(!(flags&flag_by_index[i]))continue;
		if(!type||!type->enabled||!type->initial)return EINVAL;
	}
	return 0;
}

bool ns_flag_enabled(uint32_t flag){
	namespace_type*type=ns_type_by_flag(flag);
	return type&&type->enabled&&type->initial;
}

int nsproxy_prepare(nsproxy*parent,uint64_t flags,nsproxy**out){
	nsproxy*fresh;
	int r;
	if(!out)RET(EINVAL);
	*out=NULL;
	if(!parent)RET(EINVAL);
	if((r=ns_flags_supported(flags))!=0)return r;
	if(!(flags&(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|CLONE_NEWIPC|
		CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME))){
		*out=nsproxy_get(parent);
		return 0;
	}
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(type&&type->index==NS_TIME){
			fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
			if(flags&CLONE_NEWTIME){
				if((r=ns_create(i,parent->time_for_children,parent->ns[NS_USER],
					&fresh->time_for_children))!=0)goto fail;
			}else fresh->time_for_children=ns_get(parent->time_for_children);
		}else if(type&&type->index==NS_PID){
			fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
			if(flags&CLONE_NEWPID){
				if((r=ns_create(i,parent->pid_for_children,parent->ns[NS_USER],
					&fresh->pid_for_children))!=0)goto fail;
			}else fresh->pid_for_children=ns_get(parent->pid_for_children);
		}else if(type&&(flags&type->clone_flag)){
			if((r=ns_create(i,parent->ns[i],parent->ns[NS_USER],
				&fresh->ns[i]))!=0)goto fail;
		}else fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
	}
	if(!fresh->time_for_children)
		fresh->time_for_children=fresh->ns[NS_TIME]?ns_get(fresh->ns[NS_TIME]):NULL;
	if(!fresh->pid_for_children)
		fresh->pid_for_children=fresh->ns[NS_PID]?ns_get(fresh->ns[NS_PID]):NULL;
	fresh->refs=1;
	*out=fresh;
	return 0;
fail:
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)if(fresh->ns[i])ns_put(fresh->ns[i]);
	ns_put(fresh->time_for_children);
	ns_put(fresh->pid_for_children);
	free(fresh);
	return r;
}

int nsproxy_clone(nsproxy*parent,uint64_t flags,nsproxy**out){
	nsproxy*fresh;
	uint64_t nsflags=flags&(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|
		CLONE_NEWIPC|CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME);
	int r;
	if(!parent||!out)RET(EINVAL);
	if((r=ns_flags_supported(nsflags))!=0)return r;
	if((flags&CLONE_FS)&&(flags&(CLONE_NEWNS|CLONE_NEWUSER)))RET(EINVAL);
	/* A thread cannot change time membership, and CLONE_NEWTIME uses the
	 * legacy signal byte that CLONE_VM callers reserve for clone(). */
	if((flags&CLONE_NEWTIME)&&(flags&CLONE_VM))RET(EINVAL);
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(type&&type->index==NS_TIME){
			ns_common*future,*active;
			if(flags&CLONE_NEWTIME){
				if((r=ns_create(i,parent->time_for_children,parent->ns[NS_USER],
					&active))!=0)goto fail;
				fresh->ns[i]=active;
				fresh->time_for_children=ns_get(active);
				time_ns_freeze(container_of(active,time_namespace,ns));
			}else{
				future=parent->time_for_children?:parent->ns[NS_TIME];
				/* CLONE_VM creates a thread in the caller's current time
				 * namespace.  Only a separate process enters the pending
				 * namespace prepared by unshare(CLONE_NEWTIME). */
				active=(flags&CLONE_VM)?parent->ns[NS_TIME]:future;
				fresh->ns[i]=active?ns_get(active):NULL;
				fresh->time_for_children=future?ns_get(future):NULL;
				if(!(flags&CLONE_VM)&&future&&future!=parent->ns[NS_TIME])
					time_ns_freeze(container_of(future,time_namespace,ns));
			}
		}else if(type&&type->index==NS_PID){
			ns_common*future,*active;
			if(nsflags&CLONE_NEWPID){
				if((r=ns_create(i,parent->pid_for_children,parent->ns[NS_USER],
					&active))!=0)goto fail;
				fresh->ns[i]=active;
				fresh->pid_for_children=ns_get(active);
			}else if(flags&CLONE_THREAD){
				if(parent->pid_for_children&&
					parent->pid_for_children!=parent->ns[NS_PID]){
					r=EINVAL;
					goto fail;
				}
				active=parent->ns[NS_PID];
				future=parent->pid_for_children;
				fresh->ns[i]=active?ns_get(active):NULL;
				fresh->pid_for_children=future?ns_get(future):NULL;
			}else{
				future=parent->pid_for_children?:parent->ns[NS_PID];
				fresh->ns[i]=future?ns_get(future):NULL;
				fresh->pid_for_children=future?ns_get(future):NULL;
			}
		}else if(type&&(nsflags&type->clone_flag)){
			if((r=ns_create(i,parent->ns[i],parent->ns[NS_USER],
				&fresh->ns[i]))!=0)goto fail;
		}else fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
	}
	if(!fresh->time_for_children)
		fresh->time_for_children=fresh->ns[NS_TIME]?ns_get(fresh->ns[NS_TIME]):NULL;
	if(!fresh->pid_for_children)
		fresh->pid_for_children=fresh->ns[NS_PID]?ns_get(fresh->ns[NS_PID]):NULL;
	fresh->refs=1;
	*out=fresh;
	return 0;
fail:
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)ns_put(fresh->ns[i]);
	ns_put(fresh->time_for_children);
	ns_put(fresh->pid_for_children);
	free(fresh);
	return r;
}

int nsproxy_replace(nsproxy*parent,uint8_t index,ns_common*ns,nsproxy**out){
	nsproxy*fresh;
	if(!parent||index>=NS_INDEX_MAX||!ns||!out)RET(EINVAL);
	*out=NULL;
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		if(i==NS_PID&&index==NS_PID)
			fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
		else if(i==index)fresh->ns[i]=ns_get(ns);
		else fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
	}
	if(index==NS_TIME)fresh->time_for_children=ns_get(ns);
	else fresh->time_for_children=parent->time_for_children?
		ns_get(parent->time_for_children):NULL;
	if(index==NS_PID)fresh->pid_for_children=ns_get(ns);
	else fresh->pid_for_children=parent->pid_for_children?
		ns_get(parent->pid_for_children):NULL;
	fresh->refs=1;
	*out=fresh;
	return 0;
}

int nsproxy_exec(nsproxy*parent,nsproxy**out){
	nsproxy*fresh;
	ns_common*future;
	if(!parent||!out)RET(EINVAL);
	*out=NULL;
	future=parent->time_for_children;
	if(future==parent->ns[NS_TIME])return *out=nsproxy_get(parent),0;
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)
		fresh->ns[i]=ns_get(parent->ns[i]);
	ns_put(fresh->ns[NS_TIME]);
	fresh->ns[NS_TIME]=ns_get(future);
	fresh->time_for_children=ns_get(future);
	fresh->pid_for_children=parent->pid_for_children?
		ns_get(parent->pid_for_children):NULL;
	if(future)time_ns_freeze(container_of(future,time_namespace,ns));
	fresh->refs=1;
	*out=fresh;
	return 0;
}

ns_common*nsproxy_for_children(nsproxy*proxy,uint8_t index){
	if(!proxy||index>=NS_INDEX_MAX)return NULL;
	if(index==NS_TIME)return ns_get(proxy->time_for_children);
	if(index==NS_PID)return ns_get(proxy->pid_for_children);
	return ns_get(proxy->ns[index]);
}

nsproxy*task_nsproxy_get(task*tsk){
	nsproxy*proxy=NULL;
	if(!tsk)return NULL;
	spinlock_lock(&tsk->context_lock);
	proxy=nsproxy_get(tsk->nsproxy);
	spinlock_unlock(&tsk->context_lock);
	return proxy;
}

int task_nsproxy_install(task*tsk,nsproxy*proxy){
	nsproxy*old;
	if(!tsk||!proxy)RET(EINVAL);
	spinlock_lock(&tsk->context_lock);
	old=tsk->nsproxy;
	tsk->nsproxy=proxy;
	tsk->context_generation++;
	spinlock_unlock(&tsk->context_lock);
	nsproxy_put(old);
	return 0;
}
