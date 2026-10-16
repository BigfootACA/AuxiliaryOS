/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"el2-registers.h"
#include"cpu-state.h"
#include"thread-state.h"
#include"../execution-private.h"
#include<kernel/soc/cpu.h>
#include<platform.h>

uint64_t efi_arm64_boot_mpidr(void){
	if(cpus_virt_map[0])return cpus_virt_map[0]->cpu_id|EFI_ARM64_MPIDR_RES1;
	return arm_read_mpidr();
}

int efi_arm64_el2_register_access(
	efi_execution*image,cpu_context_aarch64*frame,
	efi_arm64_el2_register reg,bool write,uint64_t*value
){
	arm64_stage1_register translation=ARM64_STAGE1_REGISTER_COUNT;
	arm64_emulated_register thread=ARM64_EMULATED_REGISTER_COUNT;
	uint64_t expected=0;
	switch(reg){
		case EFI_ARM64_EL2_SCTLR:translation=ARM64_STAGE1_SCTLR;break;
		case EFI_ARM64_EL2_TTBR0:translation=ARM64_STAGE1_TTBR0;break;
		case EFI_ARM64_EL2_TCR:translation=ARM64_STAGE1_TCR;break;
		case EFI_ARM64_EL2_MAIR:translation=ARM64_STAGE1_MAIR;break;
		case EFI_ARM64_EL2_VBAR:thread=ARM64_EMULATED_VBAR;break;
		case EFI_ARM64_EL2_TPIDR:thread=ARM64_EMULATED_TPIDR;break;
		case EFI_ARM64_EL2_SPSR:thread=ARM64_EMULATED_SPSR;break;
		case EFI_ARM64_EL2_ELR:thread=ARM64_EMULATED_ELR;break;
		case EFI_ARM64_EL2_ESR:thread=ARM64_EMULATED_ESR;break;
		case EFI_ARM64_EL2_FAR:thread=ARM64_EMULATED_FAR;break;
		case EFI_ARM64_EL2_HCR:break;
		case EFI_ARM64_EL2_CPTR:expected=EFI_ARM64_EL2_CPTR_RES1;break;
		case EFI_ARM64_EL2_CNTHCTL:expected=EFI_ARM64_EL2_COUNTER_ACCESS|EFI_ARM64_EL2_TIMER_ACCESS;break;
		case EFI_ARM64_EL2_VPIDR:expected=arm_read_midr();break;
		case EFI_ARM64_EL2_VMPIDR:expected=efi_arm64_boot_mpidr();break;
		case EFI_ARM64_EL2_CNTVOFF:case EFI_ARM64_EL2_VTTBR:case EFI_ARM64_EL2_VTCR:
		case EFI_ARM64_EL2_MDCR:case EFI_ARM64_EL2_HSTR:case EFI_ARM64_EL2_HACR:case EFI_ARM64_SP_EL1:break;
		default:return ENOSYS;
	}
	if(!image||!frame||!value)return EINVAL;
	if(image->arm64_cpu.level!=ARM64_EMULATED_LEVEL_EL2)return EPERM;
	if(reg==EFI_ARM64_EL2_HCR){
		if(write)return arm64_emulated_hcr_write(&image->arm64_cpu,*value);
		*value=image->arm64_cpu.hcr;
		return 0;
	}
	if(translation!=ARM64_STAGE1_REGISTER_COUNT){
		if(write)return efi_arm64_cpu_write_level_frame(image->domain,ARM64_STAGE1_EL2,frame,translation,*value);
		return efi_arm64_cpu_read_level(image->domain,ARM64_STAGE1_EL2,translation,value);
	}
	if(thread!=ARM64_EMULATED_REGISTER_COUNT){
		if(write)return efi_arm64_thread_write_level(image,frame,ARM64_EMULATED_LEVEL_EL2,thread,*value)?0:EFAULT;
		return arm64_emulated_register_read_level(&image->arm64_cpu,frame,ARM64_EMULATED_LEVEL_EL2,thread,value);
	}
	if(reg==EFI_ARM64_SP_EL1){
		if(write)return efi_arm64_thread_stack_write(image,frame,ARM64_EMULATED_LEVEL_EL1,*value)?0:EFAULT;
		return arm64_emulated_stack_read(&image->arm64_cpu,frame,ARM64_EMULATED_LEVEL_EL1,value);
	}
	if(write){
		uint64_t requested=*value;
		/* CPTR's baseline RES1 fields ignore attempted clearing. Other control changes
		 * require real execution support and cannot become successful no-ops. */
		if(reg==EFI_ARM64_EL2_CPTR)requested|=EFI_ARM64_EL2_CPTR_RES1;
		if(reg==EFI_ARM64_EL2_VPIDR)requested=(uint32_t)requested;
		if(requested!=expected)return ENOTSUP;
	}else *value=expected;
	return 0;
}
