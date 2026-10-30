/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/mm/page.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/task/cgroup.h>

static void task_memory_mask(nodemask_t*mask){
	task*t=task_current();
	nodemask_t memory;
	nodemask_fill(mask);
	if(t)cgroup_task_mems_allowed(t,mask);
	numa_memory_mask(&memory);
	nodemask_and(mask,mask,&memory);
}

static void mempolicy_account(page*p,int preferred){
	numa_topology_t*topology;
	int local=mempolicy_local_node();
	if(!p||!(topology=numa_topology_get()))return;
	if((unsigned)p->nid<topology->nr_nodes){
		numa_stats_t*stats=&topology->nodes[p->nid].stats;
		if(p->nid==preferred)__atomic_add_fetch(&stats->alloc_hit,1,__ATOMIC_RELAXED);
		else __atomic_add_fetch(&stats->alloc_miss,1,__ATOMIC_RELAXED);
		if(p->nid==local)__atomic_add_fetch(&stats->local_node,1,__ATOMIC_RELAXED);
		else __atomic_add_fetch(&stats->other_node,1,__ATOMIC_RELAXED);
	}
	if((unsigned)local<topology->nr_nodes&&p->nid!=local){
		numa_stats_t*stats=&topology->nodes[local].stats;
		__atomic_add_fetch(&stats->alloc_foreign,1,__ATOMIC_RELAXED);
	}
	numa_topology_put(topology);
}

page*mempolicy_alloc_accounted(
	mempolicy_t*policy,const nodemask_t*allowed,int preferred,bool strict,
	uint64_t offset,bool by_offset,uint32_t flags
){
	page*p;
	nodemask_t effective;
	(void)offset;
	(void)by_offset;
	if(!allowed||nodemask_empty(allowed))EPRET(ENOMEM);
	task_memory_mask(&effective);
	nodemask_and(&effective,&effective,allowed);
	if(nodemask_empty(&effective))EPRET(ENOMEM);
	if(preferred!=NUMA_NO_NODE&&!strict&&nodemask_test(&effective,preferred))
		p=alloc_pages_node(preferred,0,flags);
	else p=alloc_pages_policy(0,flags,&effective,strict);
	if(p&&!nodemask_test(&effective,p->nid)){
		free_pages(p,0);
		p=NULL;
	}
	if(p&&policy)mempolicy_account(p,preferred);
	return p;
}

page*mempolicy_alloc_page(
	mempolicy_t*policy,uint64_t offset,bool by_offset,uint32_t flags
){
	page*p;
	mempolicy_t*owned=NULL;
	if(!policy){
		policy=owned=mempolicy_task_ref(task_current());
	}
	if(!policy){
		nodemask_t memory;
		task_memory_mask(&memory);
		p=mempolicy_alloc_accounted(
			NULL,&memory,mempolicy_local_node(),false,offset,by_offset,flags
		);
	}else p=policy->ops->alloc(policy,offset,by_offset,flags);
	mempolicy_put(owned);
	return p;
}

int mempolicy_target_node(mempolicy_t*policy,uint64_t offset,bool by_offset){
	nodemask_t memory;
	mempolicy_t*owned=NULL;
	int local=mempolicy_local_node(),preferred=NUMA_NO_NODE;
	if(!policy)policy=owned=mempolicy_task_ref(task_current());
	if(!policy){
		task_memory_mask(&memory);
		preferred=numa_nearest_memory_node(local,&memory);
		goto done;
	}
	if(policy->mode==MPOL_INTERLEAVE){
		uint64_t index=mempolicy_interleave_index(policy,offset,by_offset);
		preferred=mempolicy_node_at(&policy->effective,index);
		goto done;
	}
	if(policy->mode==MPOL_DEFAULT||policy->mode==MPOL_LOCAL){
		task_memory_mask(&memory);
		preferred=numa_nearest_memory_node(local,&memory);
		goto done;
	}
	preferred=numa_nearest_memory_node(local,&policy->effective);
	if(preferred==NUMA_NO_NODE&&policy->mode==MPOL_PREFERRED){
		task_memory_mask(&memory);
		preferred=numa_nearest_memory_node(local,&memory);
	}
	done:
	mempolicy_put(owned);
	return preferred;
}
