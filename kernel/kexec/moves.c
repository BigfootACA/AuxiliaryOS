/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"

static bool safe_to_copy(const kexec_plan*plan,size_t index,const bool*copied){
	const kexec_staged_segment*segment=plan->segments+index;
	for(size_t i=0;i<plan->segment_count;i++){
		if(i==index||copied[i])continue;
		const kexec_staged_segment*other=plan->segments+i;
		if(kexec_ranges_overlap(segment->target,segment->size,mm_pinned_phys(other->memory),other->size))return false;
	}
	return true;
}

static int break_cycle(kexec_plan*plan,size_t index){
	kexec_staged_segment*segment=plan->segments+index;
	unsigned order=0;
	while(((size_t)PAGE_SIZE<<order)<segment->size)order++;
	mm_pinned_region*replacement=kexec_alloc_outside_targets(plan,order);
	if(!replacement)return ENOMEM;
	memcpy(mm_pinned_data(replacement),mm_pinned_data(segment->memory),segment->size);
	mm_pinned_unref(segment->memory);
	segment->memory=replacement;
	return 0;
}

int kexec_moves_build(kexec_plan*plan){
	bool copied[KEXEC_SEGMENT_LIMIT]={0};
	plan->move_count=0;
	while(plan->move_count<plan->segment_count){
		bool progress=false;
		for(size_t i=0;i<plan->segment_count;i++){
			if(copied[i]||!safe_to_copy(plan,i,copied))continue;
			kexec_staged_segment*s=plan->segments+i;
			plan->moves[plan->move_count++]=(kexec_move){mm_pinned_phys(s->memory),s->target,s->size};
			copied[i]=true;
			progress=true;
		}
		if(progress)continue;
		/* Relocate a source that actually blocks an outstanding destination.
		 * The first pending segment may only be downstream of a separate cycle. */
		size_t index=plan->segment_count;
		for(size_t i=0;index==plan->segment_count&&i<plan->segment_count;i++){
			if(copied[i])continue;
			const kexec_staged_segment*source=plan->segments+i;
			for(size_t j=0;j<plan->segment_count;j++){
				if(i==j||copied[j])continue;
				const kexec_staged_segment*destination=plan->segments+j;
				if(kexec_ranges_overlap(mm_pinned_phys(source->memory),source->size,destination->target,destination->size)){
					index=i;
					break;
				}
			}
		}
		if(index==plan->segment_count)return EINVAL;
		int error=break_cycle(plan,index);
		if(error)return error;
	}
	return 0;
}
