/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"native-objects.h"
#include"../../arch/arm64/cpu/hyp-vcpu.h"
#include<errno.h>
#include<string.h>

#define NATIVE_PSTATE_ALLOWED (UINT64_C(0xf0000000)|UINT64_C(0x03f03fcf))
#define NATIVE_CACHE_CONTROLS ((UINT64_C(1)<<0)|(UINT64_C(1)<<2)|(UINT64_C(1)<<12))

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
	/* Trapped M/C/I writes require new D/I coherency before reentry. */
	if((context->guest.sys[NATIVE_SCTLR]^state->sys[NATIVE_SCTLR])&NATIVE_CACHE_CONTROLS)
		__atomic_store_n(&vcpu->cache_ready,false,__ATOMIC_RELEASE);
	memcpy(&context->guest,state,sizeof(*state));
	context->guest.sys[NATIVE_MPIDR]|=UINT64_C(1)<<31;
	__atomic_store_n(&vcpu->stopped,false,__ATOMIC_RELEASE);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

static int supported_group(virt_state_group group,size_t size){
	if(group!=VIRT_STATE_GROUP_ARM64_NV_CONTEXT)return ENOTSUP;
	if(size!=sizeof(arm64_native_nv_context))return EINVAL;
	hyp_info info;
	if(!arm64_native_has_nv_el2()||hyp_get_info(&info)||!(info.features&HYP_FEATURE_NV_CONTEXT))return ENOTSUP;
	return 0;
}

int arm64_native_vcpu_get_state_group(arm64_native_vcpu*vcpu,virt_state_group group,void*state,size_t size){
	if(!vcpu||!state)return EINVAL;
	int result=supported_group(group,size);
	if(result)return result;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	memcpy(state,&context->nv,sizeof(context->nv));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

int arm64_native_vcpu_set_state_group(arm64_native_vcpu*vcpu,virt_state_group group,const void*state,size_t size){
	if(!vcpu||!state)return EINVAL;
	int result=supported_group(group,size);
	if(result)return result;
	const arm64_native_nv_context*nv=state;
	uint64_t allowed=ARM64_NV_CONTEXT_HCR_RW|ARM64_NV_CONTEXT_HCR_TGE;
	if(!(nv->hcr&ARM64_NV_CONTEXT_HCR_RW)||(nv->hcr&~allowed))return EINVAL;
	if(!arm64_native_claim_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	memcpy(&context->nv,nv,sizeof(context->nv));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}
