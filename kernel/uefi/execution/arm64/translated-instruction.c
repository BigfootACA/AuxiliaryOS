/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"cpu-state-private.h"
#include"../execution-private.h"
#include<arch/arm64/emulated-memory.h>

#define EFI_ARM64_SCTLR_ALIGNMENT (UINT64_C(1)<<1)
#define EFI_ARM64_PSTATE_PAN (UINT64_C(1)<<22)
#define EFI_ARM64_PSTATE_UAO (UINT64_C(1)<<23)
#define EFI_ARM64_ESR_EC_SHIFT 26U
#define EFI_ARM64_ESR_WRITE (UINT64_C(1)<<6)
#define EFI_ARM64_ESR_FSC_MASK UINT64_C(63)
#define EFI_ARM64_ESR_INSTRUCTION_32 (UINT64_C(1)<<25)

typedef struct instruction_memory{
	efi_arm64_cpu_state*state;
	cpu_context_aarch64*frame;
	arm64_stage1_translation fault;
	uint64_t address;
	bool write;
	bool sp_alignment;
}instruction_memory;

typedef struct instruction_fragment{
	uint64_t physical;
	void*data;
	size_t size;
}instruction_fragment;

static int transfer(void*context,const arm64_emulated_memory_access*access){
	instruction_memory*memory=context;
	efi_arm64_cpu_state*state=memory->state;
	memory->address=access->address;
	memory->write=access->write;
	uint64_t control=state->translation.registers[ARM64_STAGE1_SCTLR];
	if(access->sp_base&&(control&ARM64_STAGE1_SCTLR_SA)&&(memory->frame->sp&15U)){
		memory->sp_alignment=true;
		return EFAULT;
	}
	bool aligned=(control&EFI_ARM64_SCTLR_ALIGNMENT)||access->order!=ARM64_MEMORY_RELAXED;
	if(aligned&&(access->address&(access->element_size-1))){
		memory->fault.fault_status=ESR_ISS_FSC_ALIGNMENT;
		return EFAULT;
	}
	if(access->address>UINT64_MAX-access->size){
		memory->fault.fault_status=ARM64_STAGE1_ADDRESS_SIZE;
		return EFAULT;
	}
	const arm64_stage1_context stage={
		.level=ARM64_STAGE1_EL1,
		.unprivileged=access->unprivileged,
		.pan=!!(memory->frame->spsr&EFI_ARM64_PSTATE_PAN),
		.uao=!!(memory->frame->spsr&EFI_ARM64_PSTATE_UAO),
	};
	arm64_stage1_access permissions=access->write?ARM64_STAGE1_WRITE:ARM64_STAGE1_READ;
	instruction_fragment fragments[4];
	unsigned count=0;
	/* Preflight every operand/page before copying. The caller holds the
	 * Runtime lifecycle/domain/CPU locks, so authorized backing stays live. */
	for(size_t done=0;done<access->size;){
		if(count==ARRAY_SIZE(fragments))return E2BIG;
		size_t size=access->size-done;
		memory->address=access->address+done;
		int error=arm64_stage1_translate(
			&state->translation,&efi_arm64_physical_ops,state,memory->address,size,permissions,&stage,&memory->fault
		);
		if(error)return error;
		fragments[count++]=(instruction_fragment){memory->fault.physical,(uint8_t*)access->data+done,memory->fault.span};
		done+=memory->fault.span;
	}
	size_t done=0;
	for(unsigned i=0;i<count;i++){
		instruction_fragment*fragment=fragments+i;
		for(size_t offset=0;offset<fragment->size;){
			size_t size=MIN(fragment->size-offset,access->element_size-done%access->element_size);
			int error=efi_arm64_physical_copy(state,fragment->physical+offset,(uint8_t*)fragment->data+offset,size,access->write);
			if(error)return error;
			offset+=size;
			done+=size;
		}
	}
	return 0;
}

int efi_arm64_emulate_memory_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame){
	uint32_t instruction=0;
	/* Fetch the actual cached execution view, including PC retained across a
	 * TTBR write before TLBI. Its pinned RX leaf already passed ownership. */
	if(!efi_guest_memory_range(state->native_mm,frame->elr,sizeof(instruction),VM_READ|VM_EXEC))return EFAULT;
	int error=mm_copy_from_user(state->native_mm,&instruction,frame->elr,sizeof(instruction));
	if(error)return error;
	instruction_memory memory={.state=state,.frame=frame,.address=frame->far};
	error=arm64_emulate_load_store(frame,instruction,transfer,&memory);
	if(error==EFAULT){
		if(memory.sp_alignment){
			frame->esr=((uint64_t)ESR_EC_SP_ALIGN<<EFI_ARM64_ESR_EC_SHIFT)|EFI_ARM64_ESR_INSTRUCTION_32;
			frame->far=0;
		}else{
			frame->esr&=~(EFI_ARM64_ESR_FSC_MASK|EFI_ARM64_ESR_WRITE);
			frame->esr|=memory.fault.fault_status;
			if(memory.write)frame->esr|=EFI_ARM64_ESR_WRITE;
			frame->far=memory.address;
		}
	}else if(error==ENOSYS){
		frame->esr=((uint64_t)ESR_EC_UNKNOWN<<EFI_ARM64_ESR_EC_SHIFT)|EFI_ARM64_ESR_INSTRUCTION_32;
		frame->far=0;
	}
	return error;
}
