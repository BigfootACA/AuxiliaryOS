/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"execution-private.h"
#include<platform.h>
#include<reference/current_el.h>
#include<reference/sctlr.h>

#define EFI_ARM64_SYSREG(op0,op1,crn,crm,op2) (((op0)<<14)|((op1)<<11)|((crn)<<7)|((crm)<<3)|(op2))
#define EFI_ARM64_MRS_MASK UINT32_C(0xFFF00000)
#define EFI_ARM64_MRS_OPCODE UINT32_C(0xD5300000)
#define EFI_ARM64_CACHE_MASK UINT32_C(0xFFFFFFE0)

typedef enum efi_arm64_system_register{
	EFI_ARM64_CURRENT_EL=EFI_ARM64_SYSREG(3,0,4,2,2),
	EFI_ARM64_CNTFRQ=EFI_ARM64_SYSREG(3,3,14,0,0),
	EFI_ARM64_CNTPCT=EFI_ARM64_SYSREG(3,3,14,0,1),
	EFI_ARM64_CNTVCT=EFI_ARM64_SYSREG(3,3,14,0,2),
	EFI_ARM64_CTR=EFI_ARM64_SYSREG(3,3,0,0,1),
}efi_arm64_system_register;

typedef enum efi_arm64_cache_instruction{
	EFI_ARM64_DC_CVAU=0xD50B7B20,
	EFI_ARM64_DC_CVAC=0xD50B7A20,
	EFI_ARM64_DC_CIVAC=0xD50B7E20,
	EFI_ARM64_IC_IVAU=0xD50B7520,
	EFI_ARM64_IC_IALLU=0xD508751F,
	EFI_ARM64_IC_IALLUIS=0xD508711F,
}efi_arm64_cache_instruction;

#if defined(HAVE_cpu_context_aarch64)
static bool cache_instruction(efi_execution*image,cpu_context_aarch64*cpu,uint32_t instruction){
	if(instruction==EFI_ARM64_IC_IALLU||instruction==EFI_ARM64_IC_IALLUIS){
		arm_data_sync_barrier();
		if(instruction==EFI_ARM64_IC_IALLUIS)__asm__ volatile("ic ialluis":::"memory");
		else __asm__ volatile("ic iallu":::"memory");
		arm_data_sync_barrier();
		arm_ins_sync_barrier();
		return true;
	}
	efi_arm64_cache_instruction operation=instruction&EFI_ARM64_CACHE_MASK;
	if(operation!=EFI_ARM64_DC_CVAU&&operation!=EFI_ARM64_DC_CVAC&&operation!=EFI_ARM64_DC_CIVAC&&operation!=EFI_ARM64_IC_IVAU)return false;
	unsigned target=instruction&31U;
	uintn_t address=target<ARRAY_SIZE(cpu->gregs)?cpu->gregs[target]:0;
	uint32_t permissions=VM_READ;
	if((operation==EFI_ARM64_DC_CIVAC||operation==EFI_ARM64_IC_IVAU)&&arm_read_sctlr_el1().CMOW)permissions|=VM_WRITE;
	/* Pin authorized Normal RAM before dropping the VMA lock. Device mappings
	 * and other Runtimes' physical addresses cannot become cache operands. */
	mm_pinned_region*pin=NULL;
	uintn_t physical=0;
	spinlock_lock(&image->domain->mm->lock);
	for(list*l=list_first(image->domain->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(address<area->start||address>=area->end)continue;
		if((area->prot&permissions)!=permissions||!(area->flags&VM_PINNED)||!area->pinned)break;
		physical=mm_pinned_phys(area->pinned)+area->offset+address-area->start;
		pin=mm_pinned_ref(area->pinned);
		break;
	}
	spinlock_unlock(&image->domain->mm->lock);
	if(!pin)return false;
	uintn_t mapped=mm_phys_to_virt(physical);
	switch(operation){
		case EFI_ARM64_DC_CVAU:arm_clean_data_cache_to_pou_by_mva(mapped);break;
		case EFI_ARM64_DC_CVAC:arm_clean_data_cache_by_mva(mapped);break;
		case EFI_ARM64_DC_CIVAC:arm_clean_inv_data_cache_by_mva(mapped);break;
		case EFI_ARM64_IC_IVAU:arm_inv_ins_cache_to_pou_by_mva(mapped);break;
		default:break;
	}
	arm_data_sync_barrier();
	arm_ins_sync_barrier();
	mm_pinned_unref(pin);
	return true;
}
#endif

bool efi_execution_emulate_register(efi_execution*image,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	uint32_t instruction;
	uint64_t value;
	if(context->arch!=ARCH_ARM64)return false;
	if(cpu->esr_data.EC!=ESR_EC_TRAP_SYS_REG_INS&&cpu->esr_data.EC!=ESR_EC_UNKNOWN)return false;
	if(mm_copy_from_user(image->domain->mm,&instruction,cpu->elr,sizeof(instruction)))return false;
	if((instruction&EFI_ARM64_MRS_MASK)!=EFI_ARM64_MRS_OPCODE){
		if(!cache_instruction(image,cpu,instruction))return false;
		cpu->elr+=sizeof(instruction);
		return true;
	}
	efi_arm64_system_register reg=(efi_arm64_system_register)((instruction>>5)&UINT16_MAX);
	switch(reg){
		/* Report the EFI execution domain, never the EL of the host handling SVC. */
		case EFI_ARM64_CURRENT_EL:value=(uint64_t)CURR_EL0<<CURRENT_EL_BIT_OFF;break;
		case EFI_ARM64_CNTFRQ:value=arm_read_cntfrq();break;
		case EFI_ARM64_CNTPCT:value=arm_read_cntpct();break;
		case EFI_ARM64_CNTVCT:value=arm_read_cntvct();break;
		case EFI_ARM64_CTR:value=arm_read_cache_info();break;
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
