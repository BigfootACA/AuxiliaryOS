/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"cpu-state-private.h"
#include"../execution-private.h"
#include"thread-state.h"
#include<reference/current_el.h>
#include<reference/ttbr.h>
#include<reference/tcr.h>
#include<kernel/mm/memory.h>
#include<kernel/task/signal.h>

int efi_arm64_cpu_fetch_instruction(efi_execution*image,uint64_t address,uint32_t*instruction){
	if(!image||!image->domain||!instruction||!image->arm64_translation_state)return EINVAL;
	if(address>UINTN_MAX||(address&3U))return EFAULT;
	if(image->domain->execution==EFI_EXECUTION_EL1){
		exec_memory_access access={
			.operation=EXEC_MEMORY_READ,
			.address=address,
			.buffer=instruction,
			.size=sizeof(*instruction),
			.permissions=VM_READ|VM_EXEC,
		};
		int error=efi_arm64_cpu_memory_access(image,image->domain->mm,&access);
		if(error!=ENOSYS)return error;
		return mm_copy_from_executable(image->domain->mm,instruction,address,sizeof(*instruction));
	}
	efi_arm64_cpu_state*state=efi_arm64_cpu_image_state(image);
	if(!state)return EINVAL;
	/* The live binding retains this attachment. Pin the selected MM before
	 * dropping the selector lock; revocation/protection and copying are
	 * checked together under its VMA lock, without a logical translation. */
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	if(state->native_active&&address>=VIRT_USER_END){
		spinlock_unlock_irqrestore(&state->translation_lock,flags);
		return efi_arm64_upper_fetch(state,address,instruction);
	}
	mm_struct*base=image->domain->mm;
	if(!(state->translation.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))base=image->domain->physical_mm;
	mm_struct*view=mm_ref(state->native_active?state->native_mm:base);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	if(!view)return ECANCELED;
	int error=mm_copy_from_executable(view,instruction,(uintn_t)address,sizeof(*instruction));
	mm_unref(view);
	return error;
}

int efi_arm64_cpu_memory_access(efi_execution*image,mm_struct*mm,const exec_memory_access*access){
	if(!image||!access||mm!=image->domain->mm)return ENOSYS;
	efi_arm64_cpu_state*state=efi_arm64_cpu_image_state(image);
	if(!state)return ENOSYS;
	arm64_stage1_state regime;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	bool active=state->native_active;
	regime=state->translation;
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	if(!active&&(regime.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))return ENOSYS;
	if(access->size&&access->address>UINTN_MAX-access->size)return EFAULT;
	int error=0;
	arm64_stage1_access permissions=(arm64_stage1_access)access->permissions;
	const arm64_stage1_context context={.level=efi_arm64_translation_level(state)};
	for(size_t done=0;done<access->size;){
		arm64_stage1_translation translated={0};
		error=arm64_stage1_translate(
			&regime,&efi_arm64_physical_ops,state,access->address+done,
			access->size-done,permissions,&context,&translated
		);
		if(error)break;
		if(access->operation!=EXEC_MEMORY_PROBE){
			if(!access->buffer){
				error=EINVAL;
				break;
			}
			error=efi_arm64_physical_copy(
				state,translated.physical,(uint8_t*)access->buffer+done,translated.span,
				access->operation==EXEC_MEMORY_WRITE
			);
			if(error)break;
		}
		done+=translated.span;
	}
	return error;
}

bool efi_arm64_cpu_memory_fault(efi_execution*image,cpu_context*context){
	if(!image||!context||context->arch!=ARCH_ARM64)return false;
	cpu_context_aarch64*frame=&context->arm64;
	arm64_stage1_access access;
	uint64_t address;
	if(frame->esr_data.EC==ESR_EC_LOW_EL_INS_ABRT){
		access=ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE;
		address=frame->elr;
	}else if(frame->esr_data.EC==ESR_EC_LOW_EL_DATA_ABRT){
		access=frame->esr_data.ISS.data_abrt.WnR?ARM64_STAGE1_WRITE:ARM64_STAGE1_READ;
		address=frame->far;
	}else return false;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(image->domain,efi_arm64_cpu_current_level(image),&state);
	if(error)goto abort;
	if(!state->native_active){
		efi_arm64_cpu_end(state);
		return false;
	}
	arm64_stage1_translation translation={0};
	bool fallback=address<VIRT_USER_START||(address>=VIRT_USER_END&&!arm64_mmu_upper_address(round_down(address,PAGE_SIZE),PAGE_SIZE));
	if(frame->esr_data.EC==ESR_EC_LOW_EL_DATA_ABRT&&fallback){
		error=efi_arm64_emulate_memory_locked(state,frame);
		efi_arm64_cpu_end(state);
		if(!error)return true;
		if((error==EFAULT||error==ENOSYS)&&efi_arm64_exception_route(image,frame))return true;
		goto abort;
	}
	error=efi_arm64_native_map_locked(state,address,access,&translation);
	if(error==ENOTSUP&&frame->esr_data.EC==ESR_EC_LOW_EL_DATA_ABRT){
		error=efi_arm64_emulate_memory_locked(state,frame);
		efi_arm64_cpu_end(state);
		if(!error)return true;
		if((error==EFAULT||error==ENOSYS)&&efi_arm64_exception_route(image,frame))return true;
		goto abort;
	}
	if(error==EEXIST){
		error=EFAULT;
		translation.fault_status=ARM64_STAGE1_PERMISSION+3;
	}
	efi_arm64_cpu_end(state);
	if(!error)return true;
	if(error==EFAULT){
		frame->esr=(frame->esr&~UINT64_C(63))|translation.fault_status;
		if(efi_arm64_exception_route(image,frame))return true;
	}
abort:
	if(error==ECANCELED)task_exit_signal(SIGKILL);
	efi_execution_abort(image,frame->elr,"invalid translated execution mapping");
	task_exit_signal(error==ENOMEM?SIGKILL:error==ENOSYS?SIGILL:SIGSEGV);
}

bool efi_arm64_cpu_atomic_fault(efi_execution*image,cpu_context_aarch64*frame){
	if(!image||!frame||frame->esr_data.EC!=ESR_EC_UNKNOWN)return false;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(image->domain,efi_arm64_cpu_current_level(image),&state);
	if(!error){
		/* v8.0 hosts decode LSE as Undefined before translating its operand.
		 * Execute only recognized atomics here, with the same ownership and
		 * fault checks used by upper-address Data Aborts on newer hosts. */
		error=efi_arm64_emulate_atomic_locked(state,frame);
		efi_arm64_cpu_end(state);
	}
	if(!error)return true;
	if(error==ENOSYS)return false;
	if(error==EFAULT&&efi_arm64_exception_route(image,frame))return true;
	if(error==ECANCELED)task_exit_signal(SIGKILL);
	efi_execution_abort(image,frame->elr,"invalid translated atomic access");
	task_exit_signal(error==ENOMEM?SIGKILL:SIGSEGV);
}

static int resume_level(efi_domain*domain,arm64_stage1_level level){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	if(state->native_error)error=state->native_error;
	else{
		mm_struct*base=domain->mm;
		if(!(state->translation.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))base=domain->physical_mm;
		mm_struct*view=state->native_active?state->native_mm:base;
		uintn_t root=mm_virt_to_phys((uintn_t)view->root);
		mmu_table*upper=arm64_mmu_upper_root_for(view->root);
		if((arm_read_ttbr0_el1().BADDR<<1)!=root||arm_get_mmu_table_el1(1)!=upper||arm_read_tcr_el1().r.l.EPD0)mm_activate(view);
	}
	efi_arm64_cpu_end(state);
	return error;
}

int efi_arm64_cpu_resume(efi_domain*domain){
	return resume_level(domain,ARM64_STAGE1_EL1);
}

int efi_arm64_cpu_resume_image(efi_execution*image){
	if(!efi_arm64_cpu_image_state(image))return EINVAL;
	return resume_level(image->domain,efi_arm64_cpu_current_level(image));
}

bool efi_arm64_cpu_vector_restore_allowed_locked(efi_arm64_cpu_state*state,uint64_t vector){
	if(!state||!vector||(vector&(ARM64_EMULATED_VECTOR_ALIGNMENT-1))||
		vector>UINT64_MAX-ARM64_EMULATED_VECTOR_ALIGNMENT||state->translation.regime!=ARM64_STAGE1_REGIME_EL2)return false;
	if(!(state->translation.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))return false;
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL2};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_immutable_locked;
	for(size_t done=0;done<ARM64_EMULATED_VECTOR_ALIGNMENT;){
		arm64_stage1_translation result;
		int error=arm64_stage1_translate(
			&state->translation,&operations,state,vector+done,ARM64_EMULATED_VECTOR_ALIGNMENT-done,
			ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,&context,&result
		);
		if(error)return false;
		done+=result.span;
	}
	return true;
}

int efi_arm64_cpu_probe_level(efi_execution*image,arm64_stage1_level level,uint64_t address,size_t size,uint32_t permissions){
	if(!image||!image->domain||!size||address>UINT64_MAX-size)return EINVAL;
	efi_arm64_cpu_state*bound=NULL;
	if(level==ARM64_STAGE1_EL1)bound=image->arm64_translation_state;
	else if(level==ARM64_STAGE1_EL2)bound=image->arm64_el2_translation_state;
	if(!bound||bound->domain!=image->domain)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(image->domain,level,&state);
	if(error)return error;
	const arm64_stage1_context context={.level=level};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	for(size_t done=0;done<size;){
		arm64_stage1_translation result;
		error=arm64_stage1_translate(
			&state->translation,&operations,state,address+done,size-done,
			(arm64_stage1_access)permissions,&context,&result
		);
		if(error)break;
		done+=result.span;
	}
	efi_arm64_cpu_end(state);
	return error;
}

int efi_arm64_cpu_cache_pin(efi_domain*domain,uint64_t address,uint32_t permissions,mm_pinned_region**pin,uintn_t*physical){
	return efi_arm64_cpu_cache_pin_level(domain,ARM64_STAGE1_EL1,address,permissions,pin,physical);
}

int efi_arm64_cpu_cache_pin_level(
	efi_domain*domain,arm64_stage1_level level,uint64_t address,
	uint32_t permissions,mm_pinned_region**pin,uintn_t*physical
){
	if(!pin||!physical)return EINVAL;
	*pin=NULL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	const arm64_stage1_context context={.level=efi_arm64_translation_level(state)};
	arm64_stage1_translation translated={0};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	error=arm64_stage1_translate(
		&state->translation,&operations,state,address,1,
		(arm64_stage1_access)permissions,&context,&translated
	);
	if(!error){
		size_t offset=0;
		uint32_t prot=0;
		*pin=efi_arm64_physical_pin(state,round_down((uintn_t)translated.physical,PAGE_SIZE),&offset,&prot);
		if(!*pin)error=EFAULT;
		else *physical=(uintn_t)translated.physical;
	}
	efi_arm64_cpu_end(state);
	return error;
}
