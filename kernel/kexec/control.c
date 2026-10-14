/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"
#include<kernel/mm/pinned-range.h>

mm_pinned_region*kexec_alloc_outside_targets(const kexec_plan*plan,unsigned order){
	if(!plan||order>=MAX_ORDER)EPRET(EINVAL);
	if(!plan->segment_count)return mm_pinned_alloc(order);
	size_t bytes=(size_t)PAGE_SIZE<<order;
	memory_map range;
	for(size_t index=0;mm_get_phy_map_item(&range,MEM_HEAP,index);index++){
		if(!range.size||range.base>UINT64_MAX-range.size)continue;
		uint64_t end=range.base+range.size,cursor=range.base;
		while(cursor<end&&cursor<=UINTN_MAX){
			uint64_t stop=end,covered=cursor;
			for(size_t segment=0;segment<plan->segment_count;segment++){
				const kexec_staged_segment*target=plan->segments+segment;
				if(!target->size)continue;
				uint64_t last=target->target+target->size;
				if(target->target<=cursor&&last>cursor)covered=MAX(covered,last);
				else if(target->target>cursor)stop=MIN(stop,target->target);
			}
			if(covered>cursor){
				cursor=covered;
				continue;
			}
			if(stop>cursor&&bytes<=stop-cursor){
				mm_page_range_request request={
					.pages=(size_t)1<<order,
					.minimum=(uintn_t)cursor,
					.maximum=(uintn_t)MIN(stop-1,(uint64_t)UINTN_MAX),
					.alignment_pages=(size_t)1<<order,
					.policy=MM_PAGE_RANGE_FIRST,
				};
				mm_pinned_region*memory=mm_pinned_alloc_range(&request);
				if(memory)return memory;
			}
			cursor=stop;
		}
	}
	EPRET(ENOMEM);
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
