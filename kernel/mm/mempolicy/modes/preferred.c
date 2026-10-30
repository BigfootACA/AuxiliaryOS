/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/page.h>
#include<kernel/mm/mempolicy.h>

static int prepare(mempolicy_t*policy,const nodemask_t*user){
	int r=mempolicy_prepare_effective(policy,user);
	if(r)return r;
	return nodemask_empty(&policy->effective)&&policy->flags?EINVAL:0;
}

static page*alloc(mempolicy_t*policy,uint64_t offset,bool by_offset,uint32_t flags){
	nodemask_t memory;
	int local=mempolicy_local_node(),preferred=local;
	numa_memory_mask(&memory);
	if(!nodemask_empty(&policy->effective)){
		int nearest=numa_nearest_memory_node(local,&policy->effective);
		if(nearest!=NUMA_NO_NODE)preferred=nearest;
	}
	return mempolicy_alloc_accounted(
		policy,&memory,preferred,false,offset,by_offset,flags
	);
}

REGISTER_MEMPOLICY_MODE(
	preferred,MPOL_PREFERRED,"preferred",prepare,alloc
);
