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

/* The first vCPU whose MPIDR matches under mask, or -ENOENT. */
static int find(const virt_guest_psci_ops*ops,uint64_t affinity,uint64_t mask,
	unsigned*id,virt_guest_power*state){
	unsigned count=ops->count(ops->ctx);
	for(unsigned cpu=0;cpu<count;cpu++){
		uint64_t mpidr;
		virt_guest_power power;
		int r=ops->describe(ops->ctx,cpu,&mpidr,&power);
		if(r==-ENOENT)continue;
		if(r)return r;
		if((mpidr&mask)!=affinity)continue;
		*id=cpu;
		if(state)*state=power;
		return 0;
	}
	return -ENOENT;
}

static int64_t cpu_on(const virt_guest_psci_ops*ops,uint64_t affinity,
	uint64_t entry,uint64_t context,bool legacy){
	virt_guest_power power;
	unsigned id;
	if(affinity&~PSCI_MPIDR_MASK)return PSCI_RET_INVALID_PARAMS;
	if(find(ops,affinity,PSCI_MPIDR_MASK,&id,&power))return PSCI_RET_INVALID_PARAMS;
	if(power!=VIRT_GUEST_POWER_OFF)return legacy?PSCI_RET_INVALID_PARAMS:PSCI_RET_ALREADY_ON;
	if(entry&3)return PSCI_RET_INVALID_ADDRESS;
	return ops->power_on(ops->ctx,id,entry,context)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
}

/*
 * As in Linux KVM's kvm_psci_vcpu_affinity_info: an affinity level names a
 * set of vCPUs, and the answer is ON if any of them is on. A level that no
 * vCPU matches at all is invalid.
 */
static int64_t affinity_info(const virt_guest_psci_ops*ops,uint64_t affinity,uint64_t level){
	static const uint64_t masks[]={
		PSCI_MPIDR_MASK,
		PSCI_MPIDR_MASK&~UINT64_C(0xff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffff),
		PSCI_MPIDR_MASK&~UINT64_C(0xffffff),
	};
	uint64_t target;
	bool found=false;
	unsigned count;
	if(level>=ARRAY_SIZE(masks)||(affinity&~PSCI_MPIDR_MASK))return PSCI_RET_INVALID_PARAMS;
	target=affinity&masks[level];
	count=ops->count(ops->ctx);
	for(unsigned cpu=0;cpu<count;cpu++){
		virt_guest_power power;
		uint64_t mpidr;
		int r=ops->describe(ops->ctx,cpu,&mpidr,&power);
		if(r==-ENOENT)continue;
		if(r)return PSCI_RET_INVALID_PARAMS;
		if((mpidr&masks[level])!=target)continue;
		found=true;
		if(power!=VIRT_GUEST_POWER_OFF)return PSCI_0_2_AFFINITY_LEVEL_ON;
	}
	return found?PSCI_0_2_AFFINITY_LEVEL_OFF:PSCI_RET_INVALID_PARAMS;
}

int virt_guest_psci_call(const virt_guest_psci_ops*ops,uint32_t function,bool legacy,uint64_t*args){
	int64_t result=PSCI_RET_NOT_SUPPORTED;
	if(!ops||!args||!ops->count||!ops->describe)return EINVAL;
	if(legacy){
		if(function==PSCI_LEGACY_OFF){
			if(ops->power_off)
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
		if(ops->power_off)
			result=ops->power_off(ops->ctx,ops->self)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
		break;
	case PSCI_FN_SUSPEND32:
	case PSCI_FN_SUSPEND64:
		/* As Linux does, power-down emulates a state-preserving standby. */
		if(!ops->suspend)break;
		result=ops->suspend(ops->ctx,ops->self)?PSCI_RET_INTERNAL_FAILURE:PSCI_RET_SUCCESS;
		break;
	case PSCI_FN_AFFINITY32:
	case PSCI_FN_AFFINITY64:result=affinity_info(ops,args[1],args[2]);break;
	case PSCI_FN_MIGRATE_TYPE:result=PSCI_0_2_TOS_MP;break;
	case PSCI_FN_SYSTEM_OFF:
	case PSCI_FN_SYSTEM_RESET:
		/* The provider reports the event; the guest never continues. */
		if(!ops->system)break;
		ops->system(ops->ctx,function==PSCI_FN_SYSTEM_RESET);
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
