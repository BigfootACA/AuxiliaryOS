/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el1-private.h"
#include"el2-registers.h"

typedef struct thread_register{
	arm64_emulated_register firmware;
	arm64_native_sysreg native;
}thread_register;

static const thread_register banked[]={
	{ARM64_EMULATED_VBAR,NATIVE_VBAR},
	{ARM64_EMULATED_SPSR,NATIVE_SPSR},
	{ARM64_EMULATED_ELR,NATIVE_ELR},
	{ARM64_EMULATED_ESR,NATIVE_ESR},
	{ARM64_EMULATED_FAR,NATIVE_FAR},
};

static const thread_register common[]={
	{ARM64_EMULATED_TPIDR,NATIVE_TPIDR1},
	{ARM64_EMULATED_PAR,NATIVE_PAR},
	{ARM64_EMULATED_CPACR,NATIVE_CPACR},
};

int efi_el1_export(efi_execution*image,task*owner,cpu_context_aarch64*context,bool accelerate){
	efi_el1_thread*thread=image->el1;
	arm64_native_state*state=&thread->state;
	if(!thread->initialized){
		/* Native state starts empty: every register below is set here. */
		int error=thread->native?0:virt_vcpu_get_state(thread->vcpu,state,sizeof(*state));
		if(error)return error;
		thread->initialized=true;
	}
	bool nv=efi_arm64_cpu_current_level(image)==ARM64_STAGE1_EL2;
	int error=efi_el1_export_translation(image,accelerate);
	if(error)return error;
	/* NV1 leaves same-level exception state at physical EL1. A zero saved
	 * mode distinguishes that fresh hardware bank from client-owned writes
	 * at the first exit after a real S1 exception. Firmware executes its
	 * installed vector; the frontend adopts the bank before emulating it. */
	for(unsigned index=0;index<ARRAY_SIZE(banked);index++)
		state->sys[banked[index].native]=nv?0:image->arm64_cpu.registers[banked[index].firmware];
	if(nv)state->sys[NATIVE_VBAR]=image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR];
	for(unsigned index=0;index<ARRAY_SIZE(common);index++)
		state->sys[common[index].native]=image->arm64_cpu.registers[common[index].firmware];
	state->tpidr_el2=image->arm64_cpu.el2_registers[ARM64_EMULATED_TPIDR];
	memcpy(state->x,context->gregs,sizeof(state->x));
	static_assert(sizeof(state->q)==sizeof(context->vregs));
	memcpy(state->q,context->vregs,sizeof(state->q));
	state->fpcr=context->fpcr;
	state->fpsr=context->fpsr;
	state->pc=context->elr;
	state->sys[NATIVE_TPIDR0]=owner->user_tls;
	/* EFI threads share the firmware BSP identity, including images which
	 * can initiate a whole-machine handoff. Internal vCPU slot numbers are
	 * not firmware processor affinities or the physical kexec destination. */
	state->sys[NATIVE_MPIDR]=image->domain->handoff==EFI_HANDOFF_VM?0:efi_arm64_boot_mpidr();
	state->sp_el0=image->arm64_cpu.registers[ARM64_EMULATED_SP_EL0];
	state->sp_el1=nv?image->arm64_cpu.sp_el2:image->arm64_cpu.sp_el1;
	bool stack=image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]!=0;
	if(stack)state->sp_el1=context->sp;
	else state->sp_el0=context->sp;
	state->pstate=(context->spsr&ARM64_EMULATED_NZCV_MASK)|image->arm64_cpu.registers[ARM64_EMULATED_DAIF];
	state->pstate|=stack?ARM64_NATIVE_PSTATE_EL1H:ARM64_NATIVE_PSTATE_EL1T;
	thread->exception_pending=false;
	/* Native firmware takes the exported state straight from the thread. */
	error=thread->native?0:virt_vcpu_set_state(thread->vcpu,state,sizeof(*state));
	if(!error&&!thread->native&&nv&&thread->context_assistance){
		thread->nv_context=(arm64_native_nv_context){
			.hcr=image->arm64_cpu.hcr,
			.sp_el1=image->arm64_cpu.sp_el1,
			.elr=image->arm64_cpu.el2_registers[ARM64_EMULATED_ELR],
			.spsr=image->arm64_cpu.el2_registers[ARM64_EMULATED_SPSR],
			.esr=image->arm64_cpu.el2_registers[ARM64_EMULATED_ESR],
			.far=image->arm64_cpu.el2_registers[ARM64_EMULATED_FAR],
		};
		error=virt_vcpu_set_state_group(thread->vcpu,VIRT_STATE_GROUP_ARM64_NV_CONTEXT,&thread->nv_context,sizeof(thread->nv_context));
	}
	if(error)efi_el1_release_lease(thread);
	return error;
}

static bool pending_exception(const arm64_native_state*state){
	unsigned mode=state->sys[NATIVE_SPSR]&ARM64_EMULATED_MODE_MASK;
	return mode==ARM64_NATIVE_PSTATE_EL1H||mode==ARM64_NATIVE_PSTATE_EL1T;
}

void efi_el1_import(efi_execution*image,task*owner,cpu_context_aarch64*context,const virt_exit*exit){
	arm64_native_state*state=&image->el1->state;
	bool nv=efi_arm64_cpu_current_level(image)==ARM64_STAGE1_EL2;
	bool pending=nv&&pending_exception(state);
	/* Import private shadows first. A pending hardware bank is then adopted
	 * by the ordinary exception path, before interpreting its current trap. */
	if(nv&&image->el1->context_assistance){
		const arm64_native_nv_context*bank=&image->el1->nv_context;
		image->arm64_cpu.hcr=bank->hcr;
		image->arm64_cpu.sp_el1=bank->sp_el1;
		image->arm64_cpu.el2_registers[ARM64_EMULATED_ELR]=bank->elr;
		image->arm64_cpu.el2_registers[ARM64_EMULATED_SPSR]=bank->spsr;
		image->arm64_cpu.el2_registers[ARM64_EMULATED_ESR]=bank->esr;
		image->arm64_cpu.el2_registers[ARM64_EMULATED_FAR]=bank->far;
	}
	image->el1->exception_pending=pending;
	uint64_t pstate=state->pstate;
	memcpy(context->gregs,state->x,sizeof(state->x));
	memcpy(context->vregs,state->q,sizeof(state->q));
	context->fpcr=state->fpcr;
	context->fpsr=state->fpsr;
	context->elr=state->pc;
	/* This is a service/callback frame, never a host ERET to guest EL1. */
	context->spsr=pstate&ARM64_EMULATED_NZCV_MASK;
	context->esr=exit->arm64.esr;
	context->far=exit->arm64.far;
	if(!nv)for(unsigned index=0;index<ARRAY_SIZE(banked);index++)
		image->arm64_cpu.registers[banked[index].firmware]=state->sys[banked[index].native];
	/* Native zero-vector assistance changes the active physical EL1 mirror,
	 * while the logical lower VBAR remains in its separate private bank. */
	if(nv)image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR]=state->sys[NATIVE_VBAR];
	for(unsigned index=0;index<ARRAY_SIZE(common);index++)
		image->arm64_cpu.registers[common[index].firmware]=state->sys[common[index].native];
	image->arm64_cpu.el2_registers[ARM64_EMULATED_TPIDR]=state->tpidr_el2;
	bool stack=(pstate&ARM64_EMULATED_MODE_MASK)==ARM64_NATIVE_PSTATE_EL1H;
	image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]=stack;
	image->arm64_cpu.registers[ARM64_EMULATED_SP_EL0]=state->sp_el0;
	if(nv)image->arm64_cpu.sp_el2=state->sp_el1;
	else image->arm64_cpu.sp_el1=state->sp_el1;
	image->arm64_cpu.registers[ARM64_EMULATED_DAIF]=pstate&ARM64_EMULATED_DAIF_MASK;
	context->sp=stack?state->sp_el1:state->sp_el0;
	owner->user_tls=state->sys[NATIVE_TPIDR0];
}
