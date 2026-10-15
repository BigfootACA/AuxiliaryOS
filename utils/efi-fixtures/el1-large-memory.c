/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>
#include"el1-contract.h"

/* Match the original V4 Windows LoaderCode allocation which failed activation. */
#define LARGE_PAGES 232710U
#define LARGE_CANARY UINT64_C(0x12345678abcdef90)

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t index=0;index<size;index++)out[index]=in[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t index=0;index<size;index++)out[index]=value;
	return destination;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	uint64_t level;
	__asm__ volatile("mrs %0,CurrentEL":"=r"(level));
	if(level!=EFI_EL1_CURRENT_EL)return EFI_UNSUPPORTED;
	efi_boot_services*boot=system->boot_services;
	/* A real loader already owns code/data fragments when it reserves its WIM.
	 * Alternating protections also exercise the identity view's range growth. */
	efi_address fragments[32]={0};
	for(size_t index=0;index<ARRAY_SIZE(fragments);index++){
		efi_memory_type type=(index&1)?efi_loader_data:efi_loader_code;
		efi_status allocated=boot->alloc_pages(allocate_any_pages,type,1,&fragments[index]);
		if(allocated!=EFI_SUCCESS)return allocated;
	}
	efi_address memory={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_code,LARGE_PAGES,&memory);
	if(status!=EFI_SUCCESS)return status;
	volatile uint64_t*first=memory.ptr;
	volatile uint64_t*last=(void*)(uintptr_t)(memory.uintn+(uint64_t)LARGE_PAGES*EFI_EL1_PAGE_SIZE-sizeof(*last));
	first[1]=LARGE_CANARY;
	*last=~LARGE_CANARY;
	volatile uint32_t*code=memory.ptr;
	code[0]=UINT32_C(0x52800540); /* mov w0,#42 */
	code[1]=UINT32_C(0xd65f03c0); /* ret */
	__asm__ volatile("dc cvau,%0; dsb ish; ic ivau,%0; dsb ish; isb"::"r"(memory.uintn):"memory");
	unsigned(*entry)(void)=(void*)(uintptr_t)memory.uintn;
	if(entry()!=42||first[1]!=LARGE_CANARY||*last!=~LARGE_CANARY)return EFI_COMPROMISED_DATA;
	status=boot->free_pages(memory,LARGE_PAGES);
	if(status!=EFI_SUCCESS)return status;
	for(size_t index=0;index<ARRAY_SIZE(fragments);index++){
		status=boot->free_pages(fragments[index],1);
		if(status!=EFI_SUCCESS)return status;
	}
	return system->con_stdout->output_string(system->con_stdout,L"EFI_EL1_LARGE_MEMORY_PASS: LoaderCode write/execute/free\r\n");
}
