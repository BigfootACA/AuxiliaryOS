/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"native-objects.h"
#include"../../arch/arm64/cpu/hyp-vcpu.h"
#include<errno.h>
#include<string.h>

#define NATIVE_PSTATE_ALLOWED (UINT64_C(0xf0000000)|UINT64_C(0x03f03fcf))
#define NATIVE_CACHE_CONTROLS ((UINT64_C(1)<<0)|(UINT64_C(1)<<2)|(UINT64_C(1)<<12))

uint64_t arm64_native_debug_id(void){
	uint64_t id;
	__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(id));
	unsigned version=id&15;
	if(version<ARM64_DEBUG_VERSION||version>ARM64_DEBUG_MAX_LEGACY_VERSION)return 0;
	return (id&ARM64_DEBUG_COUNT_MASK)|ARM64_DEBUG_VERSION|(UINT64_C(15)<<36);
}

int arm64_native_vcpu_get_state(arm64_native_vcpu*vcpu,arm64_native_state*state){
	if(!vcpu||!state)return EINVAL;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	memcpy(state,&context->guest,sizeof(*state));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

int arm64_native_vcpu_set_state(arm64_native_vcpu*vcpu,const arm64_native_state*state){
	if(!vcpu||!state)return EINVAL;
	unsigned mode=state->pstate&31;
	if(mode!=ARM64_NATIVE_PSTATE_EL0&&mode!=ARM64_NATIVE_PSTATE_EL1T&&mode!=ARM64_NATIVE_PSTATE_EL1H)return EINVAL;
	if((state->pstate&~NATIVE_PSTATE_ALLOWED)||(state->pc&3))return EINVAL;
	if(state->sys[NATIVE_MPIDR]&~UINT64_C(0xffc1ffffff))return EINVAL;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	/* Ordinary exits reflect the same bank. Only an M/C/I transition
	 * rearms the set/way sweep and requires D/I coherency before entry.
	 */
	if((context->guest.sys[NATIVE_SCTLR]^state->sys[NATIVE_SCTLR])&NATIVE_CACHE_CONTROLS){
		__atomic_store_n(&vcpu->cache_ready,false,__ATOMIC_RELEASE);
		__atomic_store_n(&vcpu->setway_flushed,false,__ATOMIC_RELAXED);
	}
	memcpy(&context->guest,state,sizeof(*state));
	context->guest.sys[NATIVE_MPIDR]|=UINT64_C(1)<<31;
	__atomic_store_n(&vcpu->stopped,false,__ATOMIC_RELEASE);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

static int supported_group(virt_state_group group,size_t size){
	if(group==VIRT_STATE_GROUP_ARM64_DEBUG){
		if(size!=sizeof(arm64_native_debug))return EINVAL;
		return arm64_native_debug_id()?0:ENOTSUP;
	}
	unsigned feature;
	size_t expected;
	switch(group){
		case VIRT_STATE_GROUP_ARM64_NV_CONTEXT:feature=HYP_FEATURE_NV_CONTEXT;expected=sizeof(arm64_native_nv_context);break;
		case VIRT_STATE_GROUP_ARM64_NV_LOWER:feature=HYP_FEATURE_NV_LOWER_CONTROLS;expected=sizeof(arm64_native_nv_lower);break;
		default:return ENOTSUP;
	}
	if(size!=expected)return EINVAL;
	hyp_info info;
	if(!arm64_native_has_nv_el2()||hyp_get_info(&info)||!(info.features&feature))return ENOTSUP;
	return 0;
}

static int validate_lower(const arm64_native_nv_lower*lower){
	if((lower->sctlr&NATIVE_LOWER_SCTLR_RES1)!=NATIVE_LOWER_SCTLR_RES1)return EINVAL;
	arm64_stage1_state model={.regime=ARM64_STAGE1_REGIME_EL1_EL0};
	int error=arm64_stage1_register_write(&model,ARM64_STAGE1_SCTLR,lower->sctlr);
	if(!error)error=arm64_stage1_register_write(&model,ARM64_STAGE1_TCR,lower->tcr);
	return error;
}

int arm64_native_vcpu_get_state_group(arm64_native_vcpu*vcpu,virt_state_group group,void*state,size_t size){
	if(!vcpu||!state)return EINVAL;
	int result=supported_group(group,size);
	if(result)return result;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	if(group==VIRT_STATE_GROUP_ARM64_NV_CONTEXT)memcpy(state,&context->nv,sizeof(context->nv));
	else if(group==VIRT_STATE_GROUP_ARM64_DEBUG)memcpy(state,&context->guest_debug,sizeof(context->guest_debug));
	else memcpy(state,&context->lower,sizeof(context->lower));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

int arm64_native_vcpu_set_state_group(arm64_native_vcpu*vcpu,virt_state_group group,const void*state,size_t size){
	if(!vcpu||!state)return EINVAL;
	int result=supported_group(group,size);
	if(result)return result;
	if(group==VIRT_STATE_GROUP_ARM64_NV_CONTEXT){
		const arm64_native_nv_context*nv=state;
		uint64_t allowed=ARM64_NV_CONTEXT_HCR_RW|ARM64_NV_CONTEXT_HCR_TGE;
		if(!(nv->hcr&ARM64_NV_CONTEXT_HCR_RW)||(nv->hcr&~allowed))return EINVAL;
	}else if(group==VIRT_STATE_GROUP_ARM64_DEBUG){
		const arm64_native_debug*debug=state;
		if(debug->id!=arm64_native_debug_id()||(debug->mdscr&~(uint64_t)ARM64_DEBUG_MDSCR_MASK))return EINVAL;
		for(unsigned i=0;i<ARM64_DEBUG_COMPARATORS;i++){
			if(debug->breakpoints[i].control&~(uint64_t)ARM64_DEBUG_BCR_MASK)return EINVAL;
			if(debug->watchpoints[i].control&~(uint64_t)ARM64_DEBUG_WCR_MASK)return EINVAL;
		}
	}else if((result=validate_lower(state)))return result;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	if(group==VIRT_STATE_GROUP_ARM64_NV_CONTEXT)memcpy(&context->nv,state,sizeof(context->nv));
	else if(group==VIRT_STATE_GROUP_ARM64_DEBUG)memcpy(&context->guest_debug,state,sizeof(context->guest_debug));
	else memcpy(&context->lower,state,sizeof(context->lower));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}
