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
	int preferred=numa_nearest_memory_node(
		mempolicy_local_node(),&policy->effective
	);
	page*p=mempolicy_alloc_accounted(
		policy,&policy->effective,preferred,true,offset,by_offset,flags
	);
	if(!p){
		nodemask_t memory;
		numa_memory_mask(&memory);
		p=mempolicy_alloc_accounted(
			policy,&memory,preferred,false,offset,by_offset,flags
		);
	}
	return p;
}

REGISTER_MEMPOLICY_MODE(
	preferred_many,MPOL_PREFERRED_MANY,"preferred-many",prepare,alloc
);
