/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el1-private.h"

typedef struct translation_register{
	arm64_stage1_register firmware;
	arm64_native_sysreg native;
}translation_register;

static const translation_register translations[]={
	{ARM64_STAGE1_SCTLR,NATIVE_SCTLR},
	{ARM64_STAGE1_TCR,NATIVE_TCR},
	{ARM64_STAGE1_TTBR0,NATIVE_TTBR0},
	{ARM64_STAGE1_TTBR1,NATIVE_TTBR1},
	{ARM64_STAGE1_MAIR,NATIVE_MAIR},
};

void efi_el1_release_lease(efi_el1_thread*thread){
	efi_arm64_cpu_state*state=thread->translation_lease,*lower=thread->lower_translation_lease;
	thread->translation_lease=NULL;
	thread->lower_translation_lease=NULL;
	thread->unchanged_writes=false;
	thread->lower_unchanged_writes=false;
	thread->restore_vbar=false;
	if(lower)efi_arm64_cpu_run_release(lower);
	if(state)efi_arm64_cpu_run_release(state);
}

static bool lower_roots_valid(efi_arm64_cpu_state*state){
	const uint64_t*registers=state->translation.registers;
	for(arm64_stage1_register reg=ARM64_STAGE1_TTBR0;reg<=ARM64_STAGE1_TTBR1;reg++){
		uint64_t root=registers[reg]&ARM64_STAGE1_PA_MASK&~UINT64_C(1);
		if(!root&&reg==ARM64_STAGE1_TTBR0&&(registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))return false;
		if(root&&efi_arm64_physical_ops.authorize(state,root,sizeof(uint64_t),ARM64_STAGE1_READ))return false;
	}
	return true;
}

int efi_el1_export_translation(efi_execution*image,bool accelerate){
	efi_el1_thread*thread=image->el1;
	arm64_native_state*state=&thread->state;
	arm64_stage1_level level=efi_arm64_cpu_current_level(image);
	bool nv=level==ARM64_STAGE1_EL2;
	efi_arm64_cpu_state*shared=NULL,*lower=NULL;
	int error;
	if(nv&&thread->lower_assistance)error=efi_arm64_cpu_begin_pair(image->domain,&lower,&shared);
	else error=efi_arm64_cpu_begin_level(image->domain,level,&shared);
	if(error)return error;
	if(nv){
		arm64_stage1_nv_registers effective;
		error=arm64_stage1_export_nv(&shared->translation,&effective);
		if(!error){
			state->sys[NATIVE_SCTLR]=effective.sctlr;
			state->sys[NATIVE_TCR]=effective.tcr;
			state->sys[NATIVE_TTBR0]=effective.ttbr0;
			state->sys[NATIVE_TTBR1]=effective.ttbr1;
			state->sys[NATIVE_MAIR]=effective.mair;
		}
	}else for(unsigned index=0;index<ARRAY_SIZE(translations);index++)
		state->sys[translations[index].native]=shared->translation.registers[translations[index].firmware];
	bool notified=efi_arm64_cpu_unchanged_writes_allowed(shared);
	/* Native firmware walks the shared identity tables on CPU0 itself: its
	 * run holds the lease, so table rewrites wait until it has left. */
	if(!error&&(nv||thread->native||(accelerate&&notified))){
		efi_arm64_cpu_run_acquire_locked(shared);
		thread->translation_lease=shared;
		thread->unchanged_writes=notified;
		if(nv)thread->restore_vbar=efi_arm64_cpu_vector_restore_allowed_locked(shared,image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR]);
	}
	if(!error&&lower){
		thread->lower=(arm64_native_nv_lower){
			.sctlr=lower->translation.registers[ARM64_STAGE1_SCTLR],
			.ttbr0=lower->translation.registers[ARM64_STAGE1_TTBR0],
			.ttbr1=lower->translation.registers[ARM64_STAGE1_TTBR1],
			.tcr=lower->translation.registers[ARM64_STAGE1_TCR],
			.mair=lower->translation.registers[ARM64_STAGE1_MAIR],
		};
		thread->lower_unchanged_writes=efi_arm64_cpu_unchanged_writes_allowed(lower)&&lower_roots_valid(lower);
		efi_arm64_cpu_run_acquire_locked(lower);
		thread->lower_translation_lease=lower;
	}
	if(lower)efi_arm64_cpu_end_pair(lower,shared);
	else efi_arm64_cpu_end(shared);
	if(!error&&lower)error=virt_vcpu_set_state_group(thread->vcpu,VIRT_STATE_GROUP_ARM64_NV_LOWER,&thread->lower,sizeof(thread->lower));
	if(error)efi_el1_release_lease(thread);
	return error;
}
