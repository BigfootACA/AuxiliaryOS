/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"cpu-state-private.h"
#include"../execution-private.h"
#include<arch/arm64/emulated-memory.h>
#include<arch/arm64/emulated-atomic.h>

#define EFI_ARM64_SCTLR_ALIGNMENT (UINT64_C(1)<<1)
#define EFI_ARM64_PSTATE_PAN (UINT64_C(1)<<22)
#define EFI_ARM64_PSTATE_UAO (UINT64_C(1)<<23)
#define EFI_ARM64_ESR_EC_SHIFT 26U
#define EFI_ARM64_ESR_WRITE (UINT64_C(1)<<6)
#define EFI_ARM64_ESR_INSTRUCTION_32 (UINT64_C(1)<<25)
#define EFI_ARM64_INSTRUCTION_FRAGMENTS 4U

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

static int preflight(
	instruction_memory*memory,const arm64_emulated_memory_access*access,arm64_stage1_access permissions,
	instruction_fragment*fragments,unsigned*count,bool atomic
){
	efi_arm64_cpu_state*state=memory->state;
	memory->address=access->address;
	memory->write=access->write;
	uint64_t control=state->translation.registers[ARM64_STAGE1_SCTLR];
	uint64_t stack=atomic?access->address:memory->frame->sp;
	if(access->sp_base&&(control&ARM64_STAGE1_SCTLR_SA)&&(stack&15U)){
		memory->sp_alignment=true;
		return EFAULT;
	}
	bool aligned=atomic||(control&EFI_ARM64_SCTLR_ALIGNMENT)||access->order!=ARM64_MEMORY_RELAXED;
	size_t alignment=atomic?access->size:access->element_size;
	if(aligned&&(access->address&(alignment-1))){
		memory->fault.fault_status=ESR_ISS_FSC_ALIGNMENT;
		return EFAULT;
	}
	if(access->address>UINT64_MAX-access->size){
		memory->fault.fault_status=ARM64_STAGE1_ADDRESS_SIZE;
		return EFAULT;
	}
	const arm64_stage1_context stage={
		.level=efi_arm64_translation_level(state),
		.unprivileged=access->unprivileged,
		.pan=!!(memory->frame->spsr&EFI_ARM64_PSTATE_PAN),
		.uao=!!(memory->frame->spsr&EFI_ARM64_PSTATE_UAO),
	};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	*count=0;
	/* Preflight every operand/page before copying. The caller holds the
	 * Runtime lifecycle/domain/CPU locks, so authorized backing stays live. */
	for(size_t done=0;done<access->size;){
		if(*count==EFI_ARM64_INSTRUCTION_FRAGMENTS)return E2BIG;
		size_t size=access->size-done;
		memory->address=access->address+done;
		int error=arm64_stage1_translate(
			&state->translation,&operations,state,memory->address,size,permissions,&stage,&memory->fault
		);
		if(error)return error;
		if(atomic&&!memory->fault.identity&&!(memory->fault.mair&UINT8_C(0xf0))){
			memory->fault.fault_status=ESR_ISS_FSC_EXCL_ATOMIC;
			return EFAULT;
		}
		fragments[(*count)++]=(instruction_fragment){memory->fault.physical,access->data?(uint8_t*)access->data+done:NULL,memory->fault.span};
		done+=memory->fault.span;
	}
	return 0;
}

static int atomic_read(void*context,const arm64_emulated_memory_access*access,bool read_modify_write){
	instruction_memory*memory=context;
	instruction_fragment fragments[EFI_ARM64_INSTRUCTION_FRAGMENTS];
	unsigned count=0;
	arm64_emulated_memory_access checked=*access;
	checked.write=read_modify_write;
	arm64_stage1_access permissions=read_modify_write?ARM64_STAGE1_READ|ARM64_STAGE1_WRITE:ARM64_STAGE1_READ;
	int error=preflight(memory,&checked,permissions,fragments,&count,true);
	if(error)return error;
	if(count!=1)return EFAULT;
	return efi_arm64_physical_elements(memory->state,fragments[0].physical,access->data,access->size,access->element_size,0,false);
}

static int transfer(void*context,const arm64_emulated_memory_access*access){
	instruction_memory*memory=context;
	instruction_fragment fragments[EFI_ARM64_INSTRUCTION_FRAGMENTS];
	unsigned count=0;
	arm64_stage1_access permissions=access->write?ARM64_STAGE1_WRITE:ARM64_STAGE1_READ;
	int error=preflight(memory,access,permissions,fragments,&count,false);
	if(error)return error;
	size_t done=0;
	for(unsigned i=0;i<count;i++){
		instruction_fragment*fragment=fragments+i;
		error=efi_arm64_physical_elements(
			memory->state,fragment->physical,fragment->data,fragment->size,
			access->element_size,(unsigned)(done%access->element_size),access->write
		);
		if(error)return error;
		done+=fragment->size;
	}
	return 0;
}

static int fetch(void*context,uint64_t address,uint32_t*instruction){
	instruction_memory*memory=context;
	efi_arm64_cpu_state*state=memory->state;
	if(state->native_active&&address>=VIRT_USER_END)return efi_arm64_upper_fetch(state,address,instruction);
	mm_struct*view=state->native_active?state->native_mm:state->domain->mm;
	return mm_copy_from_executable(view,instruction,address,sizeof(*instruction));
}

static int compare_exchange(
	void*context,const arm64_emulated_memory_access*access,void*expected,const void*desired,bool*exchanged
){
	instruction_memory*memory=context;
	instruction_fragment fragments[EFI_ARM64_INSTRUCTION_FRAGMENTS];
	unsigned count=0;
	int error=preflight(memory,access,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE,fragments,&count,true);
	if(error)return error;
	if(count!=1)return EFAULT;
	return efi_arm64_physical_compare_exchange(memory->state,fragments[0].physical,access->size,expected,desired,exchanged);
}

static const arm64_emulated_atomic_ops atomic_ops={
	.read=atomic_read,
	.fetch=fetch,
	.compare_exchange=compare_exchange,
};

static int emulate_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame,bool atomic_only){
	uint32_t instruction=0;
	/* Fetch the actual cached execution view, including PC retained across a
	 * TTBR write before TLBI. Its pinned RX leaf already passed ownership. */
	instruction_memory memory={.state=state,.frame=frame,.address=frame->far};
	int error=fetch(&memory,frame->elr,&instruction);
	if(error)return error;
	error=ENOSYS;
	if(!atomic_only)error=arm64_emulate_load_store(frame,instruction,transfer,&memory);
	if(error==ENOSYS)error=arm64_emulate_atomic(frame,instruction,&atomic_ops,&memory);
	if(error==EFAULT){
		if(memory.sp_alignment){
			frame->esr=((uint64_t)ESR_EC_SP_ALIGN<<EFI_ARM64_ESR_EC_SHIFT)|EFI_ARM64_ESR_INSTRUCTION_32;
			frame->far=0;
		}else{
			frame->esr=((uint64_t)ESR_EC_LOW_EL_DATA_ABRT<<EFI_ARM64_ESR_EC_SHIFT)|EFI_ARM64_ESR_INSTRUCTION_32;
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

int efi_arm64_emulate_memory_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame){
	return emulate_locked(state,frame,false);
}

int efi_arm64_emulate_atomic_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame){
	return emulate_locked(state,frame,true);
}
