/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/page.h>
#include<kernel/mm/mempolicy.h>

static int prepare(mempolicy_t*policy,const nodemask_t*user){
	int r=mempolicy_prepare_effective(policy,user);
	if(r)return r;
	return nodemask_empty(&policy->effective)?EINVAL:0;
}

static page*alloc(mempolicy_t*policy,uint64_t offset,bool by_offset,uint32_t flags){
	uint64_t index=mempolicy_interleave_index(policy,offset,by_offset);
	int nid=mempolicy_node_at(&policy->effective,index);
	nodemask_t one;
	page*p;
	if(nid<0)EPRET(ENOMEM);
	nodemask_zero(&one);
	nodemask_set(&one,(unsigned)nid);
	p=mempolicy_alloc_accounted(
		policy,&one,nid,true,offset,by_offset,flags
	);
	if(!p)p=mempolicy_alloc_accounted(
		policy,&policy->effective,nid,true,offset,by_offset,flags
	);
	if(p&&p->nid==(uint16_t)nid){
		numa_topology_t*topology=numa_topology_get();
		if(topology&&(unsigned)nid<topology->nr_nodes)
			__atomic_add_fetch(
				&topology->nodes[nid].stats.interleave_hit,1,__ATOMIC_RELAXED
			);
		numa_topology_put(topology);
	}
	return p;
}

REGISTER_MEMPOLICY_MODE(
	interleave,MPOL_INTERLEAVE,"interleave",prepare,alloc
);
