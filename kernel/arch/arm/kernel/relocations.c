/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process kernel relocations
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<elf.h>
#include<kernel/core/kernel.h>

static cdecl_attr_no_stack_chk noreturn void bad_reloc(void){
	arch_set_boot_status(BOOT_STATUS_UNKNOWN_RELOC);
	cpu_freeze();
}

cdecl_attr_no_stack_chk
void do_reloc_rel(void*old,void*image,void*start,void*end){
	for(Elf32_Rel*r=start;r<(Elf32_Rel*)end;r++){
		uint32_t*dest=(void*)((uintptr_t)image+r->r_offset-VIRT_KERNEL_START);
		/* RELATIVE slots already hold their value when the image has not moved. */
		if(old==image&&ELF32_R_TYPE(r->r_info)==R_ARM_RELATIVE)continue;
		switch(ELF32_R_TYPE(r->r_info)){
			case R_ARM_RELATIVE:
				(*dest)-=(uint32_t)(uintptr_t)old;
				(*dest)+=(uint32_t)(uintptr_t)image;
			break;
			/* A static link keeps these only for undefined weak symbols, which resolve to zero. */
			case R_ARM_GLOB_DAT:
				(*dest)=0;
			break;
			case R_ARM_ABS32:
			break;
			default:bad_reloc();
		}
	}
}

cdecl_attr_no_stack_chk
void do_reloc_rela(void*old,void*image,void*start,void*end){
	for(Elf32_Rela*r=start;r<(Elf32_Rela*)end;r++){
		uint32_t*dest=(void*)((uintptr_t)image+r->r_offset-VIRT_KERNEL_START);
		if(old==image&&ELF32_R_TYPE(r->r_info)==R_ARM_RELATIVE)continue;
		switch(ELF32_R_TYPE(r->r_info)){
			case R_ARM_RELATIVE:
				(*dest)=(uint32_t)(uintptr_t)image+
					(uint32_t)r->r_addend-VIRT_KERNEL_START;
			break;
			case R_ARM_GLOB_DAT:
			case R_ARM_ABS32:
				(*dest)=(uint32_t)r->r_addend;
			break;
			default:bad_reloc();
		}
	}
}
