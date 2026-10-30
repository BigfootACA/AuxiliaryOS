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
		initial_proxy.refs=1;
		initial_ready=true;
	}
	spinlock_unlock(&initial_lock);
	return nsproxy_get(&initial_proxy);
}

int ns_flags_supported(uint64_t flags){
	if(flags&~(uint64_t)(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|CLONE_NEWIPC|
		CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET))return EINVAL;
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(!type||!(flags&type->clone_flag))continue;
		if(!type->enabled)return EINVAL;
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
		CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET))){
		*out=nsproxy_get(parent);
		return 0;
	}
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		namespace_type*type=ns_type_by_index(i);
		if(type&&(flags&type->clone_flag)){
			if((r=ns_create(i,parent->ns[i],&fresh->ns[i]))!=0)goto fail;
		}else fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
	}
	fresh->refs=1;
	*out=fresh;
	return 0;
fail:
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)if(fresh->ns[i])ns_put(fresh->ns[i]);
	free(fresh);
	return r;
}

int nsproxy_replace(nsproxy*parent,uint8_t index,ns_common*ns,nsproxy**out){
	nsproxy*fresh;
	if(!parent||index>=NS_INDEX_MAX||!ns||!out)RET(EINVAL);
	*out=NULL;
	if(!(fresh=calloc(1,sizeof(*fresh))))RET(ENOMEM);
	for(uint8_t i=0;i<NS_INDEX_MAX;i++){
		if(i==index)fresh->ns[i]=ns_get(ns);
		else fresh->ns[i]=parent->ns[i]?ns_get(parent->ns[i]):NULL;
	}
	fresh->refs=1;
	*out=fresh;
	return 0;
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
