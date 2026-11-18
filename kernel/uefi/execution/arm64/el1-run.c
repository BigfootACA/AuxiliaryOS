/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el1-private.h"
#include"thread-state.h"
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/task/handoff.h>
#include<platform.h>
#include<arch/arm64/smccc.h>
#include"../vm-handoff.h"

#define EFI_EL1_BUDGET_US 10000U

static void fault(efi_execution*image,cpu_context*context,const char*reason){
	efi_execution_report(image,context,reason);
	efi_execution_abort(image,context->arm64.elr,reason);
	task_exit_signal(SIGSEGV);
}

static bool missing_exception_vector(efi_execution*image){
	const arm64_native_state*state=&image->el1->state;
	uint64_t base=state->sys[NATIVE_VBAR];
	if(state->pc<base||state->pc-base>=ARM64_EMULATED_VECTOR_ALIGNMENT)return false;
	uint32_t instruction;
	return efi_arm64_cpu_fetch_instruction(image,state->pc,&instruction)!=0;
}

void efi_el1_run(efi_execution*image,task*owner,cpu_context*context){
	efi_el1_thread*thread=image->el1;
	if(!thread||!owner||context->arch!=ARCH_ARM64){
		fault(image,context,"invalid EL1 execution binding");
		return;
	}
	virt_engine_info info={0};
	if(!thread->native&&virt_vm_get_info(thread->domain->vm,&info)){
		fault(image,context,"unavailable EL1 execution engine");
		return;
	}
	thread->context_assistance=!!(info.features&VIRT_ENGINE_ARM64_NV_CONTEXT);
	thread->lower_assistance=!!(info.features&VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS);
	/* No spinlock or service/provider lock spans a native entry. The
	 * native primitive masks only its unsafe register transition window. */
	arm_enable_irq();
	bool first=true;
	for(;;){
		sched_handoff_checkpoint();
		if(owner->need_resched)task_yield();
		(void)signal_deliver(context);
		efi_execution_prepare_resume(&image->binding,owner,context);
		bool accelerate=!!(info.features&VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES);
		int error=efi_el1_export(image,owner,&context->arm64,accelerate);
		/* Native firmware walks the Runtime's own identity tables. */
		if(!error&&!thread->native&&(first||virt_vm_memory_revoked(thread->domain->vm)))
			error=virt_identity_memory_refresh(thread->domain->memory);
		if(error)efi_el1_release_lease(thread);
		if(error&&(error==ECANCELED||!efi_event_live(image->domain)))
			task_exit_signal(SIGKILL);
		if(error==EINTR||error==EAGAIN||error==EBUSY){
			task_yield();
			continue;
		}
		if(error){
			log_warn("EFI EL1 Runtime %llu memory/state activation failed with errno %d",(unsigned long long)image->domain->id,error);
			fault(image,context,"EL1 state or authorized memory activation failed");
			return;
		}
		first=false;
		if(image->domain->handoff==EFI_HANDOFF_VM&&
			__atomic_load_n(&image->domain->runtime_phase,__ATOMIC_ACQUIRE)==EFI_DOMAIN_RUNTIME){
			efi_el1_release_lease(thread);
			efi_vm_run(image,owner,context);
			return;
		}
		virt_exit exit={0};
		unsigned flags=thread->translation_lease?VIRT_RUN_UNCHANGED_TRANSLATION_WRITES:0;
		if(!thread->native&&image->arm64_cpu.level==ARM64_EMULATED_LEVEL_EL2){
			flags=VIRT_RUN_ARM64_NV_EL2;
			if(thread->context_assistance)flags|=VIRT_RUN_ARM64_NV_CONTEXT;
			if(thread->lower_translation_lease){
				flags|=VIRT_RUN_ARM64_NV_LOWER_CONTROLS;
				if(thread->lower_unchanged_writes)flags|=VIRT_RUN_ARM64_NV_LOWER_WRITES;
			}
			if(info.features&VIRT_ENGINE_ARM64_NV_AT)flags|=VIRT_RUN_ARM64_NV_AT;
			if((flags&VIRT_RUN_ARM64_NV_AT)&&(info.features&VIRT_ENGINE_ARM64_NV_AT_TRANSLATION_FAULTS))
				flags|=VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS;
			if(info.features&VIRT_ENGINE_ARM64_NV_REGISTERS)flags|=VIRT_RUN_ARM64_NV_REGISTERS;
			if(info.features&VIRT_ENGINE_ARM64_NV_ZERO_VBAR)flags|=VIRT_RUN_ARM64_NV_ZERO_VBAR;
			if(thread->translation_lease&&thread->restore_vbar&&(info.features&VIRT_ENGINE_ARM64_NV_RESTORE_VBAR))
				flags|=VIRT_RUN_ARM64_NV_RESTORE_VBAR;
			if(thread->translation_lease&&thread->unchanged_writes&&(info.features&VIRT_ENGINE_ARM64_NV_SCTLR_WRITES))
				flags|=VIRT_RUN_ARM64_NV_SCTLR_WRITES;
		}
		/* Native firmware runs on CPU0 itself and stores the state it left with. */
		if(thread->native)error=efi_native_run(image,owner,&exit);
		else error=virt_vcpu_run_flags(thread->vcpu,MIN(EFI_EL1_BUDGET_US,info.max_budget_us),flags,&exit);
		efi_el1_release_lease(thread);
		if(error==EAGAIN||error==EBUSY){
			task_yield();
			continue;
		}
		if(!error&&!thread->native)error=virt_vcpu_get_state(thread->vcpu,&thread->state,sizeof(thread->state));
		if(!error&&!thread->native&&(flags&VIRT_RUN_ARM64_NV_CONTEXT))
			error=virt_vcpu_get_state_group(thread->vcpu,VIRT_STATE_GROUP_ARM64_NV_CONTEXT,&thread->nv_context,sizeof(thread->nv_context));
		if(error){
			fault(image,context,"EL1 execution engine failed");
			return;
		}
		efi_el1_import(image,owner,&context->arm64,&exit);
		if(!efi_event_live(image->domain))task_exit_signal(SIGKILL);
		if(thread->exception_pending){
			arm64_native_state*state=&thread->state;
			bool adopted=efi_arm64_exception_adopt(
				image,&context->arm64,state->sys[NATIVE_ELR],state->sys[NATIVE_SPSR],state->sys[NATIVE_ESR],state->sys[NATIVE_FAR]
			);
			if(!adopted){
				fault(image,context,"unavailable virtual EL2 exception vector or invalid exception state");
				return;
			}
		}
		/* Retain a just-captured hardware bank even when memory revocation
		 * requires retrying the handler's current instruction on a new view. */
		if(exit.memory_invalidated)continue;
		if((exit.reason==VIRT_EXIT_INTERRUPT||exit.reason==VIRT_EXIT_TIMESLICE)&&missing_exception_vector(image)){
			fault(image,context,"unavailable EL1 exception vector");
			return;
		}
		switch(exit.reason){
			case VIRT_EXIT_HVC:
				if((exit.arm64.esr&UINT16_MAX)==EFI_SVC_IMMEDIATE){
					(void)efi_execution_syscall(&image->binding,owner,context);
					break;
				}
				if(image->arm64_cpu.highest_level==ARM64_EMULATED_LEVEL_EL2){
					/* Native HVC already advanced PC; the shared emulation
					 * helper accepts the original instruction address. */
					context->arm64.elr-=sizeof(uint32_t);
					if(efi_arm64_hypercall(image,&context->arm64,(uint16_t)exit.arm64.esr))break;
					context->arm64.elr+=sizeof(uint32_t);
					fault(image,context,"unavailable virtual EL2 hypercall vector or stack");
					return;
				}
				if(exit.arm64.esr&UINT16_MAX){
					fault(image,context,"unsupported EL1 hypercall immediate");
					return;
				}
				context->arm64.x0=(uint64_t)(int64_t)smccc_ret_not_supported;
				break;
			case VIRT_EXIT_SMC:
				if(exit.arm64.esr&UINT16_MAX){
					fault(image,context,"unsupported EL1 secure call immediate");
					return;
				}
				context->arm64.x0=(uint64_t)(int64_t)smccc_ret_not_supported;
				context->arm64.elr+=sizeof(uint32_t);
				break;
			case VIRT_EXIT_SYSREG:
			case VIRT_EXIT_ERET:
				if(efi_execution_emulate_native_register(image,context))break;
				fault(image,context,"unsupported EL1 system register or instruction");
				return;
			case VIRT_EXIT_WFI:
			case VIRT_EXIT_WFE:task_yield();break;
			case VIRT_EXIT_INTERRUPT:
			case VIRT_EXIT_TIMESLICE:break;
			default:
				fault(image,context,"unrecoverable EL1 exception or unauthorized physical access");
				return;
		}
	}
}
