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
	if(old==image)return;
	for(Elf32_Rel*r=start;r<(Elf32_Rel*)end;r++){
		uint32_t*dest=(void*)((uintptr_t)image+r->r_offset-VIRT_KERNEL_START);
		switch(ELF32_R_TYPE(r->r_info)){
			case R_ARM_RELATIVE:
				(*dest)-=(uint32_t)(uintptr_t)old;
				(*dest)+=(uint32_t)(uintptr_t)image;
			break;
			default:bad_reloc();
		}
	}
}

cdecl_attr_no_stack_chk
void do_reloc_rela(void*old,void*image,void*start,void*end){
	if(old==image)return;
	for(Elf32_Rela*r=start;r<(Elf32_Rela*)end;r++){
		uint32_t*dest=(void*)((uintptr_t)image+r->r_offset-VIRT_KERNEL_START);
		switch(ELF32_R_TYPE(r->r_info)){
			case R_ARM_RELATIVE:
				(*dest)=(uint32_t)(uintptr_t)image+
					(uint32_t)r->r_addend-VIRT_KERNEL_START;
			break;
			default:bad_reloc();
		}
	}
}
