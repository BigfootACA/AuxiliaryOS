/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"

static bool outside_targets(const kexec_plan*plan,mm_pinned_region*memory){
	uint64_t source=mm_pinned_phys(memory);
	for(size_t i=0;i<plan->segment_count;i++){
		const kexec_segment*s=plan->segments+i;
		if(kexec_ranges_overlap(source,mm_pinned_size(memory),s->target,s->size))return false;
	}
	return true;
}

mm_pinned_region*kexec_alloc_outside_targets(const kexec_plan*plan,unsigned order){
	if(order>=MAX_ORDER)EPRET(EINVAL);
	mm_pinned_region**blocked=calloc(KEXEC_SAFE_ALLOCATION_ATTEMPTS,sizeof(*blocked));
	if(!blocked)return NULL;
	size_t count=0,bytes=(size_t)PAGE_SIZE<<order;
	mm_pinned_region*replacement=NULL;
	for(;count<KEXEC_SAFE_ALLOCATION_ATTEMPTS&&count<KEXEC_STAGED_BYTES_LIMIT/bytes;count++){
		mm_pinned_region*memory=mm_pinned_alloc(order);
		if(!memory)break;
		if(outside_targets(plan,memory)){
			replacement=memory;
			break;
		}
		/* Holding rejected candidates prevents the allocator returning them again. */
		blocked[count]=memory;
	}
	for(size_t i=0;i<count;i++)mm_pinned_unref(blocked[i]);
	free(blocked);
	if(!replacement)errno=ENOMEM;
	return replacement;
}

mm_pinned_region*kexec_plan_control_alloc(kexec_plan*plan,unsigned order){
	if(!plan)EPRET(EINVAL);
	mutex_lock_uninterruptible(&plan->lock);
	bool allowed=plan->state==KEXEC_PLAN_PREPARING&&plan->operating&&__atomic_load_n(&plan->moves_available,__ATOMIC_ACQUIRE);
	mm_pinned_region*memory=NULL;
	if(allowed)memory=kexec_alloc_outside_targets(plan,order);
	mutex_unlock(&plan->lock);
	if(!allowed)errno=EBUSY;
	return memory;
}
