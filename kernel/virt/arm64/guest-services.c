/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/guest-services.h>
#include<linux/psci.h>
#include<arch/arm64/asm/kvm.h>
#include<errno.h>

#define PSCI_MPIDR_MASK UINT64_C(0xff00ffffff)
#define PSCI_LEGACY_OFF KVM_PSCI_FN_CPU_OFF
#define PSCI_LEGACY_ON KVM_PSCI_FN_CPU_ON

enum{
	PSCI_FN_VERSION=PSCI_0_2_FN_PSCI_VERSION,
	PSCI_FN_SUSPEND32=PSCI_0_2_FN_CPU_SUSPEND,
	PSCI_FN_SUSPEND64=PSCI_0_2_FN64_CPU_SUSPEND,
	PSCI_FN_OFF=PSCI_0_2_FN_CPU_OFF,
	PSCI_FN_ON32=PSCI_0_2_FN_CPU_ON,
	PSCI_FN_ON64=PSCI_0_2_FN64_CPU_ON,
	PSCI_FN_AFFINITY32=PSCI_0_2_FN_AFFINITY_INFO,
	PSCI_FN_AFFINITY64=PSCI_0_2_FN64_AFFINITY_INFO,
	PSCI_FN_MIGRATE_TYPE=PSCI_0_2_FN_MIGRATE_INFO_TYPE,
	PSCI_FN_SYSTEM_OFF=PSCI_0_2_FN_SYSTEM_OFF,
	PSCI_FN_SYSTEM_RESET=PSCI_0_2_FN_SYSTEM_RESET,
};

bool virt_guest_psci_known(uint32_t function,bool legacy){
	if(legacy)return function==PSCI_LEGACY_OFF||function==PSCI_LEGACY_ON;
	switch(function){
	case PSCI_FN_VERSION:
	case PSCI_FN_SUSPEND32:
	case PSCI_FN_SUSPEND64:
	case PSCI_FN_OFF:
	case PSCI_FN_ON32:
	case PSCI_FN_ON64:
	case PSCI_FN_AFFINITY32:
	case PSCI_FN_AFFINITY64:
	case PSCI_FN_MIGRATE_TYPE:
	case PSCI_FN_SYSTEM_OFF:
	case PSCI_FN_SYSTEM_RESET:return true;
	}
	return false;
}

static int64_t cpu_on(const virt_guest_psci_ops*ops,uint64_t affinity,
	uint64_t entry,uint64_t context,bool legacy){
	virt_guest_power power;
	unsigned id;
	int r;
	if(affinity&~PSCI_MPIDR_MASK)return PSCI_RET_INVALID_PARAMS;
	if((r=ops->find(ops->ctx,affinity,&id)))return PSCI_RET_INVALID_PARAMS;
	if((r=ops->power(ops->ctx,id,&power)))return PSCI_RET_INVALID_PARAMS;
	if(power!=VIRT_GUEST_POWER_OFF)return legacy?PSCI_RET_INVALID_PARAMS:PSCI_RET_ALREADY_ON;
	if(entry&3)return PSCI_RET_INVALID_ADDRESS;
	return ops->power_on(ops->ctx,id,entry,context)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
}

static int64_t affinity_info(const virt_guest_psci_ops*ops,uint64_t affinity,uint64_t level){
	static const uint64_t masks[]={
		PSCI_MPIDR_MASK,
		PSCI_MPIDR_MASK&~UINT64_C(0xff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffffff),
	};
	virt_guest_power power;
	unsigned id;
	if(level>=ARRAY_SIZE(masks)||(affinity&~PSCI_MPIDR_MASK))return PSCI_RET_INVALID_PARAMS;
	if(ops->find(ops->ctx,affinity&masks[level],&id))return PSCI_RET_INVALID_PARAMS;
	if(ops->power(ops->ctx,id,&power))return PSCI_RET_INVALID_PARAMS;
	return power==VIRT_GUEST_POWER_OFF?PSCI_0_2_AFFINITY_LEVEL_OFF:PSCI_0_2_AFFINITY_LEVEL_ON;
}

int virt_guest_psci_call(const virt_guest_psci_ops*ops,uint32_t function,bool legacy,uint64_t*args){
	int64_t result=PSCI_RET_NOT_SUPPORTED;
	if(!ops||!args||!ops->find||!ops->power)return EINVAL;
	if(legacy){
		if(function==PSCI_LEGACY_OFF){
			result=ops->power_off(ops->ctx,ops->self)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
		}else if(function==PSCI_LEGACY_ON){
			result=cpu_on(ops,args[1],args[2],args[3],true);
		}
		goto done;
	}
	if(!(function&PSCI_0_2_64BIT))
		for(unsigned i=1;i<4;i++)args[i]=(uint32_t)args[i];
	switch(function){
	case PSCI_FN_VERSION:result=PSCI_VERSION(0,2);break;
	case PSCI_FN_ON32:
	case PSCI_FN_ON64:result=cpu_on(ops,args[1],args[2],args[3],false);break;
	case PSCI_FN_OFF:
		result=ops->power_off(ops->ctx,ops->self)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
		break;
	case PSCI_FN_SUSPEND32:
	case PSCI_FN_SUSPEND64:
		/* As Linux does, power-down emulates a state-preserving standby. */
		result=ops->suspend&&ops->suspend(ops->ctx,ops->self)?
			PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
		break;
	case PSCI_FN_AFFINITY32:
	case PSCI_FN_AFFINITY64:result=affinity_info(ops,args[1],args[2]);break;
	case PSCI_FN_MIGRATE_TYPE:result=PSCI_0_2_TOS_MP;break;
	case PSCI_FN_SYSTEM_OFF:
	case PSCI_FN_SYSTEM_RESET:
		/* The provider reports the event; the guest never continues. */
		if(ops->system)ops->system(ops->ctx,function==PSCI_FN_SYSTEM_RESET);
		result=PSCI_RET_INTERNAL_FAILURE;
		break;
	default:break;
	}
done:
	args[0]=(uint64_t)result;
	args[1]=args[2]=args[3]=0;
	return 0;
}

uint64_t virt_guest_counter(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(value)::"memory");
	return value;
}

uint64_t virt_guest_counter_hz(void){
	uint64_t value;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(value));
	return value;
}
