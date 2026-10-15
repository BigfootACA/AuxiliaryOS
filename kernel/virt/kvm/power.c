/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<string.h>

void kvm_power_init(kvm_cpu*cpu,uint32_t features){
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	cpu->features=features;
	cpu->power=features&(1U<<KVM_ARM_VCPU_POWER_OFF)?KVM_POWER_STOPPED:KVM_POWER_RUNNABLE;
	cpu->waiting=false;
	cpu->reset_pending=false;
	cpu->initialized=true;
	wait_queue_wake_all(&cpu->wake);
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
}

int kvm_mp_state(kvm_cpu*cpu,mm_struct*mm,uint64_t address,bool write){
	struct kvm_mp_state state;
	if(write){
		if(mm_copy_from_user(mm,&state,address,sizeof(state)))return EFAULT;
		switch(state.mp_state){
			case KVM_MP_STATE_RUNNABLE:
			case KVM_MP_STATE_STOPPED:
			case KVM_MP_STATE_SUSPENDED:break;
			default:return EINVAL;
		}
	}
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	if(write){
		cpu->power=(kvm_cpu_power)state.mp_state;
		if(cpu->power==KVM_POWER_SUSPENDED&&cpu->interrupt_lines)cpu->power=KVM_POWER_RUNNABLE;
		cpu->waiting=false;
		wait_queue_wake_all(&cpu->wake);
	}else state.mp_state=cpu->power;
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
	if(!write&&mm_copy_to_user(mm,address,&state,sizeof(state)))return EFAULT;
	return 0;
}

/* CPU_ON only queues under power_lock; the target owns all register writes.
 * A parked KVM_RUN retains its own control mutex, so a cross-vCPU mutex
 * acquisition here would deadlock a normal concurrent SMP startup. */
int kvm_apply_reset(kvm_cpu*cpu){
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	bool reset=cpu->reset_pending,be=cpu->reset_big_endian;
	uint64_t entry=cpu->reset_entry,context=cpu->reset_context;
	cpu->reset_pending=false;
	if(reset)cpu->waiting=false;
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
	if(!reset)return 0;
	arm64_native_state state;
	kvm_initial_state(cpu,&state);
	state.pc=entry;
	state.x[0]=context;
	if(be)state.sys[NATIVE_SCTLR]|=UINT64_C(1)<<25;
	int error=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	cpu->pending=(kvm_pending_mmio){0};
	memzero(cpu->compat_spsr,sizeof(cpu->compat_spsr));
	return 0;
}

int kvm_cpu_prepare(kvm_cpu*cpu,struct kvm_run*run){
	for(;;){
		int error=kvm_apply_reset(cpu);
		if(error)return error;
		uint64_t timeout;
		error=kvm_timer_poll(cpu,&timeout);
		if(error)return error;
		uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
		if(__atomic_load_n(&run->immediate_exit,__ATOMIC_ACQUIRE)||signal_pending(task_current()))error=EINTR;
		else if(cpu->reset_pending){
			spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
			continue;
		}else if(!cpu->owner->vgic&&cpu->timer_levels!=cpu->timer_notified){
			error=EINTR;
		}else if(cpu->power!=KVM_POWER_RUNNABLE||cpu->waiting){
			/* Like Linux, immediate_exit does not itself kick a sleeping
			 * vCPU. Signals and real power/interrupt events wake this queue. */
			if(timeout!=UINT64_MAX)
				error=wait_queue_wait_guarded_irqsave_timeout(&cpu->wake,&cpu->owner->power_lock,&flags,timeout);
			else error=wait_queue_wait_guarded_irqsave(&cpu->wake,&cpu->owner->power_lock,&flags);
			spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
			if(error&&error!=ETIMEDOUT)return error;
			continue;
		}
		spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
		return error;
	}
}

bool kvm_cpu_runnable(kvm_cpu*cpu){
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	bool ready=cpu->power==KVM_POWER_RUNNABLE&&!cpu->reset_pending;
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
	return ready;
}

void kvm_cpu_wait(kvm_cpu*cpu){
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	cpu->waiting=!cpu->interrupt_lines;
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
}
