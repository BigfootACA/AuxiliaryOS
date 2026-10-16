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

typedef struct thread_register{
	arm64_emulated_register firmware;
	arm64_native_sysreg native;
}thread_register;

static const thread_register threads[]={
	{ARM64_EMULATED_VBAR,NATIVE_VBAR},
	{ARM64_EMULATED_TPIDR,NATIVE_TPIDR1},
	{ARM64_EMULATED_SPSR,NATIVE_SPSR},
	{ARM64_EMULATED_ELR,NATIVE_ELR},
	{ARM64_EMULATED_ESR,NATIVE_ESR},
	{ARM64_EMULATED_FAR,NATIVE_FAR},
	{ARM64_EMULATED_PAR,NATIVE_PAR},
	{ARM64_EMULATED_CPACR,NATIVE_CPACR},
};

void efi_el1_release_lease(efi_el1_thread*thread){
	efi_arm64_cpu_state*state=thread->translation_lease;
	thread->translation_lease=NULL;
	if(state)efi_arm64_cpu_run_release(state);
}

int efi_el1_export(efi_execution*image,task*owner,cpu_context_aarch64*context,bool accelerate){
	efi_el1_thread*thread=image->el1;
	arm64_native_state*state=&thread->state;
	if(!thread->initialized){
		int error=virt_vcpu_get_state(thread->vcpu,state,sizeof(*state));
		if(error)return error;
		thread->initialized=true;
	}
	efi_arm64_cpu_state*shared;
	int error=efi_arm64_cpu_begin(image->domain,&shared);
	if(error)return error;
	for(unsigned index=0;index<ARRAY_SIZE(translations);index++)
		state->sys[translations[index].native]=shared->translation.registers[translations[index].firmware];
	/* The first write must reach the ordinary handler and its once-only
	 * warning. A lease keeps this exact shared snapshot stable during run. */
	if(accelerate&&shared->mmu_warned&&shared->mmu_pending){
		efi_arm64_cpu_run_acquire_locked(shared);
		thread->translation_lease=shared;
	}
	efi_arm64_cpu_end(shared);
	for(unsigned index=0;index<ARRAY_SIZE(threads);index++)
		state->sys[threads[index].native]=image->arm64_cpu.registers[threads[index].firmware];
	memcpy(state->x,context->gregs,sizeof(state->x));
	static_assert(sizeof(state->q)==sizeof(context->vregs));
	memcpy(state->q,context->vregs,sizeof(state->q));
	state->fpcr=context->fpcr;
	state->fpsr=context->fpsr;
	state->pc=context->elr;
	state->sys[NATIVE_TPIDR0]=owner->user_tls;
	state->sp_el0=image->arm64_cpu.registers[ARM64_EMULATED_SP_EL0];
	state->sp_el1=image->arm64_cpu.sp_el1;
	bool stack=image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]!=0;
	if(stack)state->sp_el1=context->sp;
	else state->sp_el0=context->sp;
	state->pstate=(context->spsr&ARM64_EMULATED_NZCV_MASK)|image->arm64_cpu.registers[ARM64_EMULATED_DAIF];
	state->pstate|=stack?ARM64_NATIVE_PSTATE_EL1H:ARM64_NATIVE_PSTATE_EL1T;
	error=virt_vcpu_set_state(thread->vcpu,state,sizeof(*state));
	if(error)efi_el1_release_lease(thread);
	return error;
}

void efi_el1_import(efi_execution*image,task*owner,cpu_context_aarch64*context,const virt_exit*exit){
	arm64_native_state*state=&image->el1->state;
	memcpy(context->gregs,state->x,sizeof(state->x));
	memcpy(context->vregs,state->q,sizeof(state->q));
	context->fpcr=state->fpcr;
	context->fpsr=state->fpsr;
	context->elr=state->pc;
	/* This is a service/callback frame, never a host ERET to guest EL1. */
	context->spsr=state->pstate&ARM64_EMULATED_NZCV_MASK;
	context->esr=exit->arm64.esr;
	context->far=exit->arm64.far;
	for(unsigned index=0;index<ARRAY_SIZE(threads);index++)
		image->arm64_cpu.registers[threads[index].firmware]=state->sys[threads[index].native];
	bool stack=(state->pstate&ARM64_EMULATED_MODE_MASK)==ARM64_NATIVE_PSTATE_EL1H;
	image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]=stack;
	image->arm64_cpu.registers[ARM64_EMULATED_SP_EL0]=state->sp_el0;
	image->arm64_cpu.sp_el1=state->sp_el1;
	image->arm64_cpu.registers[ARM64_EMULATED_DAIF]=state->pstate&ARM64_EMULATED_DAIF_MASK;
	context->sp=stack?state->sp_el1:state->sp_el0;
	owner->user_tls=state->sys[NATIVE_TPIDR0];
}
