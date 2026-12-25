/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec"
#include"kexec-private.h"
#include<kernel/mm/inventory.h>
#include<kernel/mm/inventory-capture.h>
#include<kernel/power/suspend.h>
#include<kernel/security/security.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/core/device-pm.h>

static uint32_t required_capabilities(const kexec_target*target){
	uint32_t needed=KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF;
	switch(target->kind){
		case KEXEC_ENTRY_ARM64_IMAGE:needed|=KEXEC_BACKEND_ARM64_IMAGE;break;
		case KEXEC_ENTRY_ARM64_CONTINUATION:needed|=KEXEC_BACKEND_ARM64_CONTINUATION;break;
		case KEXEC_ENTRY_ARM64_RAW:needed|=KEXEC_BACKEND_ARM64_RAW;break;
	}
	needed|=target->level==KEXEC_LEVEL_EL1?KEXEC_BACKEND_EL1:KEXEC_BACKEND_EL2;
	if(target->translated)needed|=KEXEC_BACKEND_ARM64_MMU;
	return needed;
}

static bool backend_valid(const kexec_backend_ops*ops,const kexec_target*target){
	if(!ops||!ops->name||!ops->prepare||!ops->quiesce||!ops->rollback||!ops->release||!ops->commit)return false;
	uint32_t required=required_capabilities(target);
	return (ops->capabilities&required)==required;
}

static void release_backend(kexec_plan*plan,bool rollback){
	const kexec_backend_ops*ops=plan->backend;
	if(ops&&plan->backend_prepared){
		if(rollback)ops->rollback(plan,plan->context);
		ops->release(plan,plan->context);
	}
	plan->backend_prepared=false;
	plan->backend=NULL;
	plan->context=NULL;
	__atomic_store_n(&plan->moves_available,false,__ATOMIC_RELEASE);
	plan->move_count=0;
	if(plan->active)suspend_allow();
	kexec_plan_unclaim(plan);
}

int kexec_plan_prepare(kexec_plan*plan,const kexec_backend_ops*backend,void*context){
	if(!plan)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	int error=0;
	if(plan->operating||plan->state!=KEXEC_PLAN_BUILDING)error=EBUSY;
	else if(!backend_valid(backend,&plan->target))error=ENOTSUP;
	else error=kexec_target_validate(plan);
	if(!error)error=kexec_plan_claim(plan);
	if(!error){
		plan->operating=true;
		__atomic_store_n(&plan->state,KEXEC_PLAN_PREPARING,__ATOMIC_RELEASE);
	}
	mutex_unlock(&plan->lock);
	if(error)return error;
	/* Boot-exit prepares through here too: no capture while devices sleep. */
	if(suspend_inhibit_transition()){
		char id[64]="";
		bool running=device_pm_current(id,sizeof(id));
		log_warn("cannot prepare while a suspend cycle runs%s%s",running?": ":"",id);
		error=EBUSY;
	}else error=kexec_moves_build(plan);
	if(!error){
		__atomic_store_n(&plan->moves_available,true,__ATOMIC_RELEASE);
		plan->backend=backend;
		plan->context=context;
		/* release must handle partially constructed backend resources too. */
		plan->backend_prepared=true;
		error=backend->prepare(plan,context);
	}
	if(error)release_backend(plan,false);
	mutex_lock_uninterruptible(&plan->lock);
	__atomic_store_n(&plan->state,error?KEXEC_PLAN_BUILDING:KEXEC_PLAN_READY,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return error;
}

int kexec_plan_quiesce(kexec_plan*plan){
	if(!plan)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	if(plan->operating||plan->state!=KEXEC_PLAN_READY){
		mutex_unlock(&plan->lock);
		return EBUSY;
	}
	plan->operating=true;
	__atomic_store_n(&plan->state,KEXEC_PLAN_QUIESCING,__ATOMIC_RELEASE);
	mutex_unlock(&plan->lock);
	security_audit_drain(SECURITY_AUDIT_DRAIN_MS);
	int error=plan->backend->quiesce(plan,plan->context);
	mm_inventory_capture_guard inventory={0};
	if(!error&&plan->physical_reservation_tracked){
		/* Another CPU may hold an inventory lock for a moment. */
		uint64_t deadline=timer_read_milliseconds()+1000;
		while(!mm_inventory_capture_begin(&inventory)){
			if(timer_read_milliseconds()>=deadline){
				error=EBUSY;
				break;
			}
			task_yield();
		}
		if(!error&&mm_phy_reservation_generation()!=plan->physical_reservation_generation)error=ESTALE;
	}
	if(!error){
		kexec_reserved_range ranges[KEXEC_SEGMENT_LIMIT];
		for(size_t i=0;i<plan->segment_count;i++)
			ranges[i]=(kexec_reserved_range){
				.base=plan->segments[i].target,
				.size=plan->segments[i].size,
			};
		error=kexec_reserved_seal(ranges,plan->segment_count,
			plan->reserved_tracked?&plan->reserved_generation:NULL);
	}
	mm_inventory_capture_end(&inventory);
	if(error)release_backend(plan,true);
	mutex_lock_uninterruptible(&plan->lock);
	__atomic_store_n(&plan->state,error?KEXEC_PLAN_BUILDING:KEXEC_PLAN_QUIESCED,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return error;
}

int kexec_plan_cancel(kexec_plan*plan){
	if(!plan)return EINVAL;
	mutex_lock_uninterruptible(&plan->lock);
	if(plan->operating||plan->state==KEXEC_PLAN_COMMITTED){
		mutex_unlock(&plan->lock);
		return EBUSY;
	}
	if(plan->state==KEXEC_PLAN_CANCELLED){
		mutex_unlock(&plan->lock);
		return 0;
	}
	bool rollback=plan->state==KEXEC_PLAN_QUIESCED;
	plan->operating=true;
	mutex_unlock(&plan->lock);
	if(rollback)kexec_reserved_unseal();
	release_backend(plan,rollback);
	mutex_lock_uninterruptible(&plan->lock);
	__atomic_store_n(&plan->state,KEXEC_PLAN_CANCELLED,__ATOMIC_RELEASE);
	plan->operating=false;
	mutex_unlock(&plan->lock);
	return 0;
}

noreturn void kexec_plan_commit(kexec_plan*plan){
	PANIC_IF(!plan,"kexec commit without a prepared plan");
	mutex_lock_uninterruptible(&plan->lock);
	bool ready=!plan->operating&&plan->active&&plan->state==KEXEC_PLAN_QUIESCED&&plan->backend;
	if(ready){
		plan->operating=true;
		__atomic_store_n(&plan->state,KEXEC_PLAN_COMMITTED,__ATOMIC_RELEASE);
	}
	mutex_unlock(&plan->lock);
	PANIC_IF(!ready,"kexec commit without quiesced resources");
	plan->backend->commit(plan,plan->context);
	panic("kexec backend %s returned from commit",plan->backend->name);
}
