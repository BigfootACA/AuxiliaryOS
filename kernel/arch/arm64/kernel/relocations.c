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
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<limits.h>
#include<elf.h>
#include<kernel/core/kernel.h>
#include<stringlib.h>

#define memcpy __memcpy_aarch64

static cdecl_attr_no_stack_chk noreturn void bad_reloc(){
	arch_set_boot_status(BOOT_STATUS_UNKNOWN_RELOC);
	cpu_freeze();
}

cdecl_attr_no_stack_chk
bool arm64_reloc_rela_apply(const Elf64_Rela*r,void*image){
	uint64_t*val=(void*)image+r->r_offset-VIRT_KERNEL_START;
	switch(ELF64_R_TYPE(r->r_info)){
		case R_AARCH64_RELATIVE:
			(*val)=(uint64_t)image+r->r_addend-VIRT_KERNEL_START;
		return true;
		/* A static link keeps these only for undefined weak symbols, which resolve to zero. */
		case R_AARCH64_GLOB_DAT:
		case R_AARCH64_ABS64:
			(*val)=(uint64_t)r->r_addend;
		return true;
		default:return false;
	}
}

cdecl_attr_no_stack_chk
void do_reloc_rela(void*old,void*image,void*start,void*end){
	for(Elf64_Rela*r=start;r<(Elf64_Rela*)end;r++){
		/* RELATIVE slots already hold their value when the image has not moved. */
		if(old==image&&ELF64_R_TYPE(r->r_info)==R_AARCH64_RELATIVE)continue;
		if(!arm64_reloc_rela_apply(r,image))bad_reloc();
	}
}

cdecl_attr_no_stack_chk
void do_reloc_rel(void*old,void*image,void*start,void*end){
	if(old==image)return;
	for(Elf64_Rel*r=start;r<(Elf64_Rel*)end;r++){
		uint64_t*dest=(void*)image+r->r_offset-VIRT_KERNEL_START;
		switch(ELF64_R_TYPE(r->r_info)){
			case R_AARCH64_RELATIVE:
				(*dest)-=(uint64_t)old;
				(*dest)+=(uint64_t)image;
			break;
			default:bad_reloc();
		}
	}
}
