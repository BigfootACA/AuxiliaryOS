/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec"
#include"kexec-private.h"

static mutex handoff_lock=mutex_initiator("kexec-arbitration");
static kexec_plan*active_plan;

bool kexec_range_valid(uint64_t start,size_t size){
	return size&&start<=PHY_ADDR_MAX&&size-1<=PHY_ADDR_MAX-start;
}

bool kexec_ranges_overlap(uint64_t a,size_t a_size,uint64_t b,size_t b_size){
	return a<b+b_size&&b<a+a_size;
}

kexec_plan*kexec_plan_create(const kexec_target*target){
	if(
		!target||(
			target->kind!=KEXEC_ENTRY_ARM64_IMAGE&&target->kind!=KEXEC_ENTRY_ARM64_CONTINUATION&&target->kind!=KEXEC_ENTRY_ARM64_RAW
		)||
		(target->level!=KEXEC_LEVEL_EL1&&target->level!=KEXEC_LEVEL_EL2)
	)EPRET(EINVAL);
	kexec_plan*plan=zalloc(sizeof(*plan));
	if(!plan)return NULL;
	mutex_init(&plan->lock,"kexec-plan");
	plan->target=*target;
	plan->state=KEXEC_PLAN_BUILDING;
	return plan;
}

void kexec_plan_track_reserved_generation(kexec_plan*plan,uint64_t generation){
	if(!plan)return;
	mutex_lock_uninterruptible(&plan->lock);
	plan->reserved_generation=generation;
	plan->reserved_tracked=true;
	mutex_unlock(&plan->lock);
}

void kexec_plan_track_physical_reservation_generation(kexec_plan*plan,uint64_t generation){
	if(!plan)return;
	mutex_lock_uninterruptible(&plan->lock);
	plan->physical_reservation_generation=generation;
	plan->physical_reservation_tracked=true;
	mutex_unlock(&plan->lock);
}

int kexec_plan_claim(kexec_plan*plan){
	mutex_lock_uninterruptible(&handoff_lock);
	int error=active_plan?EBUSY:0;
	if(!error){
		active_plan=plan;
		plan->active=true;
	}
	mutex_unlock(&handoff_lock);
	return error;
}

void kexec_plan_unclaim(kexec_plan*plan){
	mutex_lock_uninterruptible(&handoff_lock);
	if(active_plan==plan)active_plan=NULL;
	plan->active=false;
	mutex_unlock(&handoff_lock);
}

kexec_plan_state kexec_plan_get_state(const kexec_plan*plan){
	return plan?__atomic_load_n(&plan->state,__ATOMIC_ACQUIRE):KEXEC_PLAN_CANCELLED;
}

const kexec_target*kexec_plan_target(const kexec_plan*plan){
	return plan?&plan->target:NULL;
}

int kexec_plan_update_target(kexec_plan*plan,const kexec_target*target){
	if(!plan||!target)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	int error=0;
	if(plan->operating||plan->state!=KEXEC_PLAN_READY)error=EBUSY;
	else if(target->kind!=plan->target.kind||target->level!=plan->target.level)error=EINVAL;
	else if(target->translated&&!(plan->backend->capabilities&KEXEC_BACKEND_ARM64_MMU))error=ENOTSUP;
	else{
		kexec_target original=plan->target;
		plan->target=*target;
		error=kexec_target_validate(plan);
		if(error)plan->target=original;
	}
	mutex_unlock(&plan->lock);
	return error;
}

const kexec_move*kexec_plan_moves(const kexec_plan*plan,size_t*count){
	if(!count)return NULL;
	*count=0;
	if(!plan||!__atomic_load_n(&plan->moves_available,__ATOMIC_ACQUIRE))return NULL;
	*count=plan->move_count;
	return plan->moves;
}

int kexec_plan_destroy(kexec_plan*plan){
	if(!plan)return EINVAL;
	int error=kexec_plan_cancel(plan);
	if(error)return error;
	kexec_plan_discard_resources(plan);
	free(plan);
	return 0;
}
