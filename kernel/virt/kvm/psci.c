/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Guest firmware only. These calls never operate the host's PSCI provider. */

#include"kvm-private.h"
#include<linux/psci.h>
#include<kernel/virt/guest-services.h>
#include<errno.h>
#include<string.h>

#define PSCI_SCTLR_EE (UINT64_C(1)<<25)

typedef struct kvm_psci_ctx{
	kvm_cpu*cpu;
	struct kvm_run*run;
	bool big_endian;
}kvm_psci_ctx;

static unsigned psci_count(void*data){
	kvm_psci_ctx*ctx=data;
	return ARRAY_SIZE(ctx->cpu->owner->cpus);
}

static int psci_describe(void*data,unsigned id,uint64_t*mpidr,virt_guest_power*state){
	kvm_psci_ctx*ctx=data;
	if(id>=ARRAY_SIZE(ctx->cpu->owner->cpus))return -ENOENT;
	kvm_cpu*target=ctx->cpu->owner->cpus[id];
	if(!target||!target->initialized)return -ENOENT;
	*mpidr=target->mpidr;
	switch(target->power){
	case KVM_POWER_STOPPED:*state=VIRT_GUEST_POWER_OFF;break;
	case KVM_POWER_SUSPENDED:*state=VIRT_GUEST_POWER_SUSPENDED;break;
	default:*state=VIRT_GUEST_POWER_ON;break;
	}
	return 0;
}

static int psci_on(void*data,unsigned id,uint64_t entry,uint64_t context){
	kvm_psci_ctx*ctx=data;
	kvm_cpu*target=ctx->cpu->owner->cpus[id];
	if(!target)return -ENOENT;
	target->reset_entry=entry;
	target->reset_context=context;
	target->reset_big_endian=ctx->big_endian;
	target->reset_pending=true;
	target->waiting=false;
	target->power=KVM_POWER_RUNNABLE;
	wait_queue_wake_all(&target->wake);
	return 0;
}

static int psci_off(void*data,unsigned id){
	kvm_psci_ctx*ctx=data;
	kvm_cpu*target=ctx->cpu->owner->cpus[id];
	if(!target)return -ENOENT;
	target->power=KVM_POWER_STOPPED;
	return 0;
}

static int psci_suspend(void*data,unsigned id){
	kvm_psci_ctx*ctx=data;
	kvm_cpu*target=ctx->cpu->owner->cpus[id];
	if(!target)return -ENOENT;
	target->waiting=!target->interrupt_lines;
	return 0;
}

static int psci_system(void*data,bool reset){
	kvm_psci_ctx*ctx=data;
	for(unsigned id=0;id<ARRAY_SIZE(ctx->cpu->owner->cpus);id++){
		kvm_cpu*target=ctx->cpu->owner->cpus[id];
		if(!target)continue;
		target->power=KVM_POWER_STOPPED;
		target->reset_pending=false;
		target->waiting=false;
		wait_queue_wake_all(&target->wake);
	}
	struct kvm_run*run=ctx->run;
	run->exit_reason=KVM_EXIT_SYSTEM_EVENT;
	memzero(&run->system_event,sizeof(run->system_event));
	run->system_event.type=reset?KVM_SYSTEM_EVENT_RESET:KVM_SYSTEM_EVENT_SHUTDOWN;
	run->system_event.ndata=1;
	return 0;
}

int kvm_hypercall(kvm_cpu*cpu,struct kvm_run*run,const virt_exit*exit,bool*userspace){
	arm64_native_state state;
	int error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	/* HVC's preferred exception return address is already the next PC;
	 * trapped SMC's preferred return is the instruction itself. */
	if(exit->reason==VIRT_EXIT_SMC)state.pc+=4;
	*userspace=false;
	bool modern=cpu->features&(1U<<KVM_ARM_VCPU_PSCI_0_2);
	int event=run->exit_reason;
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	if(!(exit->arm64.esr&0xffff)){
		kvm_psci_ctx context={
			.cpu=cpu,.run=run,
			.big_endian=!!(state.sys[NATIVE_SCTLR]&PSCI_SCTLR_EE),
		};
		virt_guest_psci_ops ops={
			.ctx=&context,.self=cpu->id,
			.count=psci_count,.describe=psci_describe,.power_on=psci_on,
			.power_off=psci_off,.suspend=psci_suspend,.system=psci_system,
		};
		error=virt_guest_psci_call(&ops,(uint32_t)state.x[0],!modern,state.x);
	}else{
		state.x[0]=(uint64_t)(int64_t)PSCI_RET_NOT_SUPPORTED;
		state.x[1]=state.x[2]=state.x[3]=0;
	}
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
	if(error)return error;
	/* A system event is delivered to userspace instead of a PSCI answer. */
	if(run->exit_reason==KVM_EXIT_SYSTEM_EVENT&&event!=KVM_EXIT_SYSTEM_EVENT){
		*userspace=true;
		return 0;
	}
	return virt_vcpu_set_state(cpu->core,&state,sizeof(state));
}
