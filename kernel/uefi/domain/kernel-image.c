/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"physical-map-private.h"
#include<kernel/core/sections.h>
#include<kernel/mm/vma.h>

typedef struct image_section{
	const uint8_t*start;
	const uint8_t*end;
	uint32_t prot;
}image_section;

static const image_section image_sections[]={
	{setupdata_start,setupdata_end,VM_READ|VM_WRITE},
	{setupcode_start,setupcode_end,VM_READ|VM_EXEC},
	{mmudata_start,mmudata_end,VM_READ|VM_WRITE},
	{text_start,text_end,VM_READ|VM_EXEC},
	/* Include orphan writable sections between .data and .bss, such as
	 * .dynamic and .got.plt. All boundaries are rounded to EFI pages. */
	{data_start,bss_end,VM_READ|VM_WRITE},
	{got_start,got_end,VM_READ|VM_WRITE},
	{setupstack_start,setupstack_end,VM_READ|VM_WRITE},
	/* The early allocation arena has SHF_WRITE|SHF_EXECINSTR in the image. */
	{setupheap_start,setupheap_end,VM_READ|VM_WRITE|VM_EXEC},
};

bool efi_kernel_image_intersects(uintn_t first,size_t length){
	uintn_t base=(uintn_t)image_phy_start,size=(uintn_t)kernel_end-(uintn_t)kernel_start;
	if(!length||!size)return false;
	if(first>=base)return first-base<size;
	return length>base-first;
}

bool efi_kernel_image_page(uintn_t physical,efi_memory_type*type,uint32_t*prot){
	uintn_t base=(uintn_t)image_phy_start,size=(uintn_t)kernel_end-(uintn_t)kernel_start;
	if(!type||!prot||physical%PAGE_SIZE||physical<base||physical-base>=size)return false;
	uintn_t address=(uintn_t)kernel_start+(physical-base);
	/* Read-only .rodata, initdata, symbols, relocation/dynamic metadata and
	 * alignment gaps remain Runtime Code with RO|XP unless a section says
	 * otherwise. Every page of the original image survives ExitBootServices. */
	*prot=VM_READ;
	for(size_t i=0;i<ARRAY_SIZE(image_sections);i++){
		const image_section*section=image_sections+i;
		uintn_t first=round_down((uintn_t)section->start,PAGE_SIZE),last=round_up((uintn_t)section->end,PAGE_SIZE);
		if(section->start==section->end||address<first||address>=last)continue;
		*prot=section->prot;
		break;
	}
	*type=(*prot&VM_EXEC)||!(*prot&VM_WRITE)?efi_rs_code:efi_rs_data;
	return true;
}
