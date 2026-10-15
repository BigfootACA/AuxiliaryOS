/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Guest firmware only. These calls never operate the host's PSCI provider. */

#include"kvm-private.h"
#include<linux/psci.h>
#include<errno.h>
#include<string.h>

#define PSCI_MPIDR_MASK UINT64_C(0xff00ffffff)
#define PSCI_SCTLR_EE (UINT64_C(1)<<25)

typedef enum kvm_psci_function{
	KVM_PSCI_LEGACY_OFF=KVM_PSCI_FN_CPU_OFF,
	KVM_PSCI_LEGACY_ON=KVM_PSCI_FN_CPU_ON,
	KVM_PSCI_VERSION=PSCI_0_2_FN_PSCI_VERSION,
	KVM_PSCI_SUSPEND32=PSCI_0_2_FN_CPU_SUSPEND,
	KVM_PSCI_SUSPEND64=PSCI_0_2_FN64_CPU_SUSPEND,
	KVM_PSCI_OFF=PSCI_0_2_FN_CPU_OFF,
	KVM_PSCI_ON32=PSCI_0_2_FN_CPU_ON,
	KVM_PSCI_ON64=PSCI_0_2_FN64_CPU_ON,
	KVM_PSCI_AFFINITY32=PSCI_0_2_FN_AFFINITY_INFO,
	KVM_PSCI_AFFINITY64=PSCI_0_2_FN64_AFFINITY_INFO,
	KVM_PSCI_MIGRATE_TYPE=PSCI_0_2_FN_MIGRATE_INFO_TYPE,
	KVM_PSCI_SYSTEM_OFF=PSCI_0_2_FN_SYSTEM_OFF,
	KVM_PSCI_SYSTEM_RESET=PSCI_0_2_FN_SYSTEM_RESET,
}kvm_psci_function;

static int64_t cpu_on(kvm_cpu*source,const arm64_native_state*state,bool legacy){
	uint64_t affinity=state->x[1];
	if(affinity&~PSCI_MPIDR_MASK)return PSCI_RET_INVALID_PARAMS;
	kvm_vm*vm=source->owner;
	kvm_cpu*target=NULL;
	for(unsigned id=0;id<ARRAY_SIZE(vm->cpus);id++){
		kvm_cpu*candidate=vm->cpus[id];
		if(candidate&&(candidate->mpidr&PSCI_MPIDR_MASK)==affinity){
			target=candidate;
			break;
		}
	}
	if(!target||!target->initialized)return PSCI_RET_INVALID_PARAMS;
	if(target->power!=KVM_POWER_STOPPED)return legacy?PSCI_RET_INVALID_PARAMS:PSCI_RET_ALREADY_ON;
	if(state->x[2]&3)return PSCI_RET_INVALID_ADDRESS;
	target->reset_entry=state->x[2];
	target->reset_context=state->x[3];
	target->reset_big_endian=!!(state->sys[NATIVE_SCTLR]&PSCI_SCTLR_EE);
	target->reset_pending=true;
	target->waiting=false;
	target->power=KVM_POWER_RUNNABLE;
	wait_queue_wake_all(&target->wake);
	return PSCI_RET_SUCCESS;
}

static int64_t affinity_info(kvm_cpu*source,uint64_t affinity,uint64_t level){
	static const uint64_t masks[]={
		PSCI_MPIDR_MASK,
		PSCI_MPIDR_MASK&~UINT64_C(0xff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffffff),
	};
	if(level>=ARRAY_SIZE(masks)||(affinity&~PSCI_MPIDR_MASK))return PSCI_RET_INVALID_PARAMS;
	uint64_t mask=masks[level];
	bool found=false;
	for(unsigned id=0;id<ARRAY_SIZE(source->owner->cpus);id++){
		kvm_cpu*target=source->owner->cpus[id];
		if(!target||!target->initialized||(target->mpidr&mask)!=(affinity&mask))continue;
		found=true;
		if(target->power!=KVM_POWER_STOPPED)return PSCI_0_2_AFFINITY_LEVEL_ON;
	}
	return found?PSCI_0_2_AFFINITY_LEVEL_OFF:PSCI_RET_INVALID_PARAMS;
}

static void system_event(kvm_cpu*source,struct kvm_run*run,unsigned type){
	for(unsigned id=0;id<ARRAY_SIZE(source->owner->cpus);id++){
		kvm_cpu*target=source->owner->cpus[id];
		if(!target)continue;
		target->power=KVM_POWER_STOPPED;
		target->reset_pending=false;
		target->waiting=false;
		wait_queue_wake_all(&target->wake);
	}
	run->exit_reason=KVM_EXIT_SYSTEM_EVENT;
	memzero(&run->system_event,sizeof(run->system_event));
	run->system_event.type=type;
	run->system_event.ndata=1;
}

int kvm_hypercall(kvm_cpu*cpu,struct kvm_run*run,const virt_exit*exit,bool*userspace){
	arm64_native_state state;
	int error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	/* HVC's preferred exception return address is already the next PC;
	 * trapped SMC's preferred return is the instruction itself. */
	if(exit->reason==VIRT_EXIT_SMC)state.pc+=4;
	kvm_psci_function function=(kvm_psci_function)(uint32_t)state.x[0];
	int64_t result=PSCI_RET_NOT_SUPPORTED;
	*userspace=false;
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	bool modern=cpu->features&(1U<<KVM_ARM_VCPU_PSCI_0_2);
	if(exit->arm64.esr&0xffff)goto done;
	if(!modern){
		if(function==KVM_PSCI_LEGACY_OFF){
			cpu->power=KVM_POWER_STOPPED;
			result=PSCI_RET_SUCCESS;
		}else if(function==KVM_PSCI_LEGACY_ON)result=cpu_on(cpu,&state,true);
		goto done;
	}
	if(!((uint32_t)function&PSCI_0_2_64BIT))
		for(unsigned reg=1;reg<4;reg++)state.x[reg]=(uint32_t)state.x[reg];
	switch(function){
		case KVM_PSCI_VERSION:result=PSCI_VERSION(0,2);break;
		case KVM_PSCI_ON32:
		case KVM_PSCI_ON64:result=cpu_on(cpu,&state,false);break;
		case KVM_PSCI_OFF:
			cpu->power=KVM_POWER_STOPPED;
			result=PSCI_RET_SUCCESS;
			break;
		case KVM_PSCI_SUSPEND32:
		case KVM_PSCI_SUSPEND64:
			/* Like Linux, emulate power-down as state-preserving standby. */
			cpu->waiting=!cpu->interrupt_lines;
			result=PSCI_RET_SUCCESS;
			break;
		case KVM_PSCI_AFFINITY32:
		case KVM_PSCI_AFFINITY64:result=affinity_info(cpu,state.x[1],state.x[2]);break;
		case KVM_PSCI_MIGRATE_TYPE:result=PSCI_0_2_TOS_MP;break;
		case KVM_PSCI_SYSTEM_OFF:
		case KVM_PSCI_SYSTEM_RESET:
			system_event(cpu,run,function==KVM_PSCI_SYSTEM_OFF?KVM_SYSTEM_EVENT_SHUTDOWN:KVM_SYSTEM_EVENT_RESET);
			result=PSCI_RET_INTERNAL_FAILURE;
			*userspace=true;
			break;
		default:break;
	}
done:
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
	state.x[0]=result;
	state.x[1]=state.x[2]=state.x[3]=0;
	return virt_vcpu_set_state(cpu->core,&state,sizeof(state));
}
