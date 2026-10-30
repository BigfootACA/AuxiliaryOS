/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/page.h>
#include<kernel/mm/mempolicy.h>

static int prepare(mempolicy_t*policy,const nodemask_t*user){
	nodemask_t empty,memory;
	nodemask_zero(&empty);
	if(policy->flags||!nodemask_equal(user,&empty))return EINVAL;
	numa_memory_mask(&memory);
	nodemask_copy(&policy->effective,&memory);
	return 0;
}

static page*alloc(mempolicy_t*policy,uint64_t offset,bool by_offset,uint32_t flags){
	nodemask_t memory;
	numa_memory_mask(&memory);
	return mempolicy_alloc_accounted(
		policy,&memory,mempolicy_local_node(),false,offset,by_offset,flags
	);
}

REGISTER_MEMPOLICY_MODE(
	default,MPOL_DEFAULT,"default",prepare,alloc
);
