/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"execution-private.h"
#include<platform.h>

#define EFI_ARM64_SYSREG(op0,op1,crn,crm,op2) (((op0)<<14)|((op1)<<11)|((crn)<<7)|((crm)<<3)|(op2))
#define EFI_ARM64_MRS_MASK UINT32_C(0xFFF00000)
#define EFI_ARM64_MRS_OPCODE UINT32_C(0xD5300000)

typedef enum efi_arm64_system_register{
	EFI_ARM64_CNTFRQ=EFI_ARM64_SYSREG(3,3,14,0,0),
	EFI_ARM64_CNTPCT=EFI_ARM64_SYSREG(3,3,14,0,1),
	EFI_ARM64_CNTVCT=EFI_ARM64_SYSREG(3,3,14,0,2),
}efi_arm64_system_register;

bool efi_execution_emulate_register(efi_execution*image,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	uint32_t instruction;
	uint64_t value;
	if(context->arch!=ARCH_ARM64||cpu->esr_data.EC!=ESR_EC_TRAP_SYS_REG_INS)return false;
	if(mm_copy_from_user(image->domain->mm,&instruction,cpu->elr,sizeof(instruction)))return false;
	if((instruction&EFI_ARM64_MRS_MASK)!=EFI_ARM64_MRS_OPCODE)return false;
	efi_arm64_system_register reg=(efi_arm64_system_register)((instruction>>5)&UINT16_MAX);
	switch(reg){
		case EFI_ARM64_CNTFRQ:value=arm_read_cntfrq();break;
		case EFI_ARM64_CNTPCT:value=arm_read_cntpct();break;
		case EFI_ARM64_CNTVCT:value=arm_read_cntvct();break;
		default:return false;
	}
	unsigned target=instruction&31U;
	if(target<ARRAY_SIZE(cpu->gregs))cpu->gregs[target]=value;
	cpu->elr+=sizeof(instruction);
	return true;
#else
	(void)image;
	(void)context;
	return false;
#endif
}
