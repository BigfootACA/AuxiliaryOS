/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"thread-state.h"
#include"../execution-private.h"
#include<reference/esr.h>

typedef enum efi_arm64_pstate_opcode{
	EFI_ARM64_ERET=0xD69F03E0,
	EFI_ARM64_DAIF_SET=0xD50340DF,
	EFI_ARM64_DAIF_CLEAR=0xD50340FF,
	EFI_ARM64_SPSEL_IMMEDIATE=0xD50040BF,
}efi_arm64_pstate_opcode;

#define EFI_ARM64_PSTATE_IMMEDIATE_MASK UINT32_C(0xfffff0ff)

static bool guest_range(efi_execution*image,uint64_t address,size_t size,uint32_t permissions){
	if(!size||address>UINTN_MAX||size>UINTN_MAX-address)return false;
	uintn_t cursor=address,end=cursor+size;
	spinlock_lock(&image->domain->mm->lock);
	for(list*l=list_first(image->domain->mm->areas);l&&cursor<end;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->end<=cursor)continue;
		if(area->start>cursor||!(area->flags&VM_PINNED)||!area->pinned||(area->prot&permissions)!=permissions)break;
		cursor=MIN(end,area->end);
	}
	spinlock_unlock(&image->domain->mm->lock);
	return cursor==end;
}

static bool valid_stack(efi_execution*image,uint64_t stack){
	return stack&&!(stack&15U)&&guest_range(image,stack-1,1,VM_READ|VM_WRITE);
}

bool efi_arm64_thread_write(
	efi_execution*image,cpu_context_aarch64*frame,
	arm64_emulated_register reg,uint64_t value
){
	arm64_emulated_cpu candidate=image->arm64_cpu;
	cpu_context_aarch64 context=*frame;
	if(arm64_emulated_register_write(&candidate,&context,reg,value))return false;
	if(reg==ARM64_EMULATED_VBAR){
		uint64_t vector=candidate.registers[ARM64_EMULATED_VBAR];
		if(vector&&!guest_range(image,vector,ARM64_EMULATED_VECTOR_ALIGNMENT,VM_READ|VM_EXEC))return false;
	}
	if(context.sp!=frame->sp&&!valid_stack(image,context.sp))return false;
	image->arm64_cpu=candidate;
	*frame=context;
	return true;
}

bool efi_arm64_exception_route(efi_execution*image,cpu_context_aarch64*frame){
	arm64_emulated_cpu candidate=image->arm64_cpu;
	cpu_context_aarch64 context=*frame;
	uint64_t vector;
	if(arm64_emulated_exception_vector(&candidate,&vector)||!guest_range(image,vector,4,VM_READ|VM_EXEC))return false;
	uint64_t syndrome=frame->esr,address=frame->far;
	esr_ec reason=(esr_ec)((syndrome>>26)&63U);
	esr_ec logical=reason;
	switch(reason){
		case ESR_EC_LOW_EL_INS_ABRT:logical=ESR_EC_CUR_EL_INS_ABRT;break;
		case ESR_EC_LOW_EL_DATA_ABRT:logical=ESR_EC_CUR_EL_DATA_ABRT;break;
		case ESR_EC_LOW_EL_BREAK:logical=ESR_EC_CUR_EL_BREAK;break;
		case ESR_EC_LOW_EL_STEP:logical=ESR_EC_CUR_EL_STEP;break;
		case ESR_EC_LOW_EL_WATCH:logical=ESR_EC_CUR_EL_WATCH;break;
		case ESR_EC_UNKNOWN:case ESR_EC_TRAP_SYS_REG_INS:case ESR_EC_BRK_AARCH64:
			address=0;
			break;
		default:break;
	}
	syndrome=(syndrome&~(UINT64_C(63)<<26))|((uint64_t)logical<<26);
	if(arm64_emulated_exception_enter(&candidate,&context,syndrome,address)||!valid_stack(image,context.sp))return false;
	image->arm64_cpu=candidate;
	*frame=context;
	return true;
}

bool efi_arm64_exception_return(efi_execution*image,cpu_context_aarch64*frame){
	arm64_emulated_cpu candidate=image->arm64_cpu;
	cpu_context_aarch64 context=*frame;
	if(arm64_emulated_exception_return(&candidate,&context))return false;
	if((context.elr&3U)||!guest_range(image,context.elr,4,VM_READ|VM_EXEC)||!valid_stack(image,context.sp))return false;
	image->arm64_cpu=candidate;
	*frame=context;
	return true;
}

bool efi_arm64_pstate_instruction(efi_execution*image,cpu_context_aarch64*frame,uint32_t instruction){
	if(instruction==EFI_ARM64_ERET)return efi_arm64_exception_return(image,frame);
	efi_arm64_pstate_opcode operation=instruction&EFI_ARM64_PSTATE_IMMEDIATE_MASK;
	uint64_t immediate=(instruction>>8)&15U;
	if(operation==EFI_ARM64_SPSEL_IMMEDIATE){
		if(!efi_arm64_thread_write(image,frame,ARM64_EMULATED_SPSEL,immediate))return false;
	}else if(operation==EFI_ARM64_DAIF_SET||operation==EFI_ARM64_DAIF_CLEAR){
		uint64_t value=image->arm64_cpu.registers[ARM64_EMULATED_DAIF];
		if(operation==EFI_ARM64_DAIF_SET)value|=immediate<<6;
		else value&=~(immediate<<6);
		if(!efi_arm64_thread_write(image,frame,ARM64_EMULATED_DAIF,value))return false;
	}else return false;
	frame->elr+=sizeof(instruction);
	return true;
}
