/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "mempolicy"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/task/cgroup.h>

const mempolicy_mode_ops*mempolicy_mode_find(unsigned mode){
	FOREACH_INITDATA(INITDATA_MEMPOLICY_MODE,item){
		const mempolicy_mode_ops*ops=item.data->value;
		if(ops&&ops->mode==mode)return ops;
	}
	return NULL;
}

static spinlock rebind_lock=spinlock_initiator;

static int node_ordinal(const nodemask_t*mask,unsigned node){
	int ordinal=0;
	for(int nid=nodemask_first(mask);nid>=0;nid=nodemask_next(mask,(unsigned)nid)){
		if((unsigned)nid==node)return ordinal;
		ordinal++;
	}
	return -1;
}

static void map_ordinals(
	nodemask_t*dst,const nodemask_t*src,const nodemask_t*basis,
	const nodemask_t*allowed,bool by_bit
){
	nodemask_zero(dst);
	for(int nid=nodemask_first(src);nid>=0;nid=nodemask_next(src,(unsigned)nid)){
		int index=by_bit?nid:node_ordinal(basis,(unsigned)nid);
		int target=index<0?NUMA_NO_NODE:mempolicy_node_at(allowed,(unsigned)index);
		if(target>=0)nodemask_set(dst,(unsigned)target);
	}
}

mempolicy_t*mempolicy_ref(mempolicy_t*policy){
	if(policy)__atomic_add_fetch(&policy->refs,1,__ATOMIC_RELAXED);
	return policy;
}

void mempolicy_put(mempolicy_t*policy){
	if(policy&&!__atomic_sub_fetch(&policy->refs,1,__ATOMIC_ACQ_REL))free(policy);
}

static int mempolicy_map_relative(nodemask_t*dst,const nodemask_t*user){
	nodemask_t memory;
	numa_memory_mask(&memory);
	map_ordinals(dst,user,user,&memory,false);
	return 0;
}

int mempolicy_prepare_effective(mempolicy_t*policy,const nodemask_t*user){
	nodemask_t memory;
	if(!policy)RET(EINVAL);
	if(cgroup_task_mems_allowed(task_current(),&memory))
		numa_memory_mask(&memory);
	if(has_bit(policy->flags,MPOL_F_RELATIVE_NODES))
		mempolicy_map_relative(&policy->effective,user);
	else nodemask_and(&policy->effective,user,&memory);
	nodemask_copy(&policy->basis,&memory);
	if(!has_bit(policy->flags,MPOL_USER_NODEMASK_FLAGS))
		nodemask_copy(&policy->user,&policy->effective);
	return 0;
}

int mempolicy_rebind(mempolicy_t*policy,const nodemask_t*allowed){
	nodemask_t effective,user;
	if(!policy||!allowed)RET(EINVAL);
	nodemask_zero(&effective);
	spinlock_lock(&rebind_lock);
	nodemask_copy(&user,&policy->user);
	switch(policy->mode){
		case MPOL_DEFAULT:
		case MPOL_LOCAL:
			nodemask_copy(&effective,allowed);
			break;
		case MPOL_PREFERRED:
			nodemask_and(&effective,&user,allowed);
			if(nodemask_empty(&effective))nodemask_copy(&effective,allowed);
			break;
		case MPOL_BIND:
		case MPOL_INTERLEAVE:
		case MPOL_PREFERRED_MANY:
			if(has_bit(policy->flags,MPOL_F_RELATIVE_NODES))
				map_ordinals(&effective,&user,&user,allowed,false);
			else if(has_bit(policy->flags,MPOL_F_STATIC_NODES))
				nodemask_and(&effective,&user,allowed);
			else map_ordinals(
				&effective,&policy->effective,&policy->basis,allowed,false
			);
			if(nodemask_empty(&effective))nodemask_copy(&effective,allowed);
			break;
		default:break;
	}
	nodemask_copy(&policy->effective,&effective);
	nodemask_copy(&policy->basis,allowed);
	if(!has_bit(policy->flags,MPOL_USER_NODEMASK_FLAGS))
		nodemask_copy(&policy->user,&effective);
	spinlock_unlock(&rebind_lock);
	return 0;
}

mempolicy_t*mempolicy_create(unsigned mode,unsigned flags,const nodemask_t*user){
	mempolicy_t*policy;
	nodemask_t empty;
	if(flags&~(MPOL_F_STATIC_NODES|MPOL_F_RELATIVE_NODES))EPRET(EINVAL);
	if((flags&MPOL_F_STATIC_NODES)&&(flags&MPOL_F_RELATIVE_NODES))EPRET(EINVAL);
	const mempolicy_mode_ops*ops=mempolicy_mode_find(mode);
	if(!ops)EPRET(EINVAL);
	nodemask_zero(&empty);
	if(!user)user=&empty;
	if(!(policy=zalloc(sizeof(*policy))))EPRET(ENOMEM);
	policy->refs=1;
	policy->mode=(uint16_t)mode;
	policy->flags=(uint16_t)flags;
	policy->ops=ops;
	nodemask_copy(&policy->user,user);
	if(ops->prepare(policy,user))goto invalid;
	return policy;
invalid:
	free(policy);
	EPRET(EINVAL);
}

int mempolicy_local_node(void){
	task*t=task_current();
	int nid=t?numa_cpu_node((unsigned)cpu_get_number()):NUMA_NO_NODE;
	return nid==NUMA_NO_NODE?0:nid;
}

int mempolicy_node_at(const nodemask_t*mask,uint64_t ordinal){
	if(!mask)return NUMA_NO_NODE;
	unsigned count=nodemask_weight(mask);
	if(!count)return NUMA_NO_NODE;
	ordinal%=count;
	for(int nid=nodemask_first(mask);nid>=0;nid=nodemask_next(mask,(unsigned)nid))
		if(!ordinal--)return nid;
	return NUMA_NO_NODE;
}

uint64_t mempolicy_interleave_index(
	mempolicy_t*policy,uint64_t offset,bool by_offset
){
	task*t=task_current();
	(void)policy;
	if(by_offset)return offset;
	return t?__atomic_fetch_add(&t->mempolicy_cursor,1,__ATOMIC_RELAXED):0;
}

int mempolicy_next_node(mempolicy_t*policy){
	if(!policy||policy->mode!=MPOL_INTERLEAVE)RET(EINVAL);
	uint64_t index=mempolicy_interleave_index(policy,0,false);
	return mempolicy_node_at(&policy->effective,index);
}

mempolicy_t*mempolicy_task_ref(task*t){
	mempolicy_t*policy;
	if(!t)return NULL;
	spinlock_lock(&t->mempolicy_lock);
	policy=mempolicy_ref(t->mempolicy);
	spinlock_unlock(&t->mempolicy_lock);
	return policy;
}

void mempolicy_task_replace(task*t,mempolicy_t*policy){
	mempolicy_t*old;
	if(!t){mempolicy_put(policy);return;}
	spinlock_lock(&t->mempolicy_lock);
	old=t->mempolicy;
	t->mempolicy=policy;
	t->mempolicy_cursor=0;
	spinlock_unlock(&t->mempolicy_lock);
	mempolicy_put(old);
}

void mempolicy_task_release(task*t){
	mempolicy_t*policy=NULL;
	if(!t)return;
	spinlock_lock(&t->mempolicy_lock);
	policy=t->mempolicy;
	t->mempolicy=NULL;
	spinlock_unlock(&t->mempolicy_lock);
	mempolicy_put(policy);
}
