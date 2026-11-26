/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>
#include<efi/protocols/memory_attribute.h>
#include"el1-contract.h"

#ifndef EFI_VM_SPIN
#define EFI_VM_SPIN 0
#endif
#ifndef EFI_VM_FOREIGN
#define EFI_VM_FOREIGN 0
#endif
#ifndef EFI_VM_ATTRIBUTES
#define EFI_VM_ATTRIBUTES 0
#endif
#ifndef EFI_VM_PROVIDER_EXIT
#define EFI_VM_PROVIDER_EXIT 0
#endif
#ifndef EFI_VM_PROVIDER_FLOOD
#define EFI_VM_PROVIDER_FLOOD 0
#endif
#ifndef EFI_VM_PROVIDER_BAD_CONTRACT
#define EFI_VM_PROVIDER_BAD_CONTRACT 0
#endif
#ifndef EFI_VM_PROVIDER_CALLS
#define EFI_VM_PROVIDER_CALLS 1
#endif

void*memcpy(void*out,const void*in,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=((const uint8_t*)in)[i];
	return out;
}
void*memset(void*out,int value,size_t length){
	for(size_t i=0;i<length;i++)((volatile uint8_t*)out)[i]=(uint8_t)value;
	return out;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	uint64_t foreign=0;
	efi_memory_attribute_protocol*attributes=NULL;
	efi_address attribute_page={.uintn=0};
	if(EFI_VM_ATTRIBUTES){
		const efi_guid guid=EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID;
		if(boot->locate_proto((void*)&guid,NULL,(void**)&attributes)!=EFI_SUCCESS)return EFI_UNSUPPORTED;
		if(boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&attribute_page)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	}
	if(EFI_VM_FOREIGN){
		const efi_guid guid=EFI_EL1_FOREIGN_GUID;
		efi_el1_foreign*request=NULL;
		if(boot->locate_proto((void*)&guid,NULL,(void**)&request)!=EFI_SUCCESS)return EFI_LOAD_ERROR;
		foreign=request->address;
	}
	uint8_t map[8192];
	uintn_t size=sizeof(map),key,stride;
	uint32_t version;
	if(boot->get_mem_map(&size,(void*)map,&key,&stride,&version)!=EFI_SUCCESS)return EFI_LOAD_ERROR;
	if(boot->exit_boot_services(image,key^UINT64_C(0x80000000))!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	efi_status status=EFI_INVALID_PARAMETER;
	for(unsigned attempt=0;attempt<8&&status==EFI_INVALID_PARAMETER;attempt++){
		size=sizeof(map);
		status=boot->get_mem_map(&size,(void*)map,&key,&stride,&version);
		if(status!=EFI_SUCCESS)return status;
		status=boot->exit_boot_services(image,key);
	}
	if(status!=EFI_SUCCESS)return status;
	if(EFI_VM_ATTRIBUTES){
		status=attributes->set_memory_attributes(attributes,attribute_page.uintn,PAGE_SIZE,EFI_MEMORY_XP);
		if(status!=EFI_SUCCESS)return status;
		status=attributes->set_memory_attributes(attributes,attribute_page.uintn,PAGE_SIZE,UINT64_C(0x80000000));
		if(status!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
		register uint64_t x0 __asm__("x0")=UINT32_C(0x84000008);
		__asm__ volatile("hvc #0":"+r"(x0)::"memory");
	}
	uint64_t sctlr;
	__asm__ volatile("mrs %0,sctlr_el1":"=r"(sctlr));
	sctlr&=~UINT64_C(0x1005);
	__asm__ volatile("dsb sy; msr sctlr_el1,%0; isb; msr daifset,#15"::"r"(sctlr):"memory");
	if(EFI_VM_SPIN)for(;;)__asm__ volatile("nop");
	if(EFI_VM_FOREIGN){
		*(volatile uint64_t*)(uintptr_t)foreign=UINT64_C(0xdeadbeef);
		for(;;)__asm__ volatile("wfi");
	}
	register uint64_t x0 __asm__("x0")=UINT32_C(0x84000008);
#if EFI_VM_PROVIDER_EXIT
	for(unsigned attempt=0;attempt<EFI_VM_PROVIDER_CALLS;attempt++){
		x0=UINT32_C(0x84000000);
		register uint64_t x8 __asm__("x8")=UINT64_C(132);
		register uint64_t x9 __asm__("x9")=UINT64_MAX;
		register uint64_t x10 __asm__("x10")=UINT64_MAX;
#if EFI_VM_PROVIDER_BAD_CONTRACT
		x8=0;
		__asm__ volatile("hvc #0xef10":"+r"(x0),"+r"(x8),"+r"(x9),"+r"(x10)::"memory");
		if(x0!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
#elif EFI_VM_PROVIDER_FLOOD
		__asm__ volatile("hvc #0xef10":"+r"(x0),"+r"(x8),"+r"(x9),"+r"(x10)::"memory");
#else
		__asm__ volatile("hvc #0":"+r"(x0),"+r"(x8),"+r"(x9),"+r"(x10)::"memory");
#endif
	}
	x0=UINT32_C(0x84000008);
	__asm__ volatile("hvc #0":"+r"(x0)::"memory");
#else
	__asm__ volatile("hvc #0":"+r"(x0)::"memory");
#endif
	for(;;)__asm__ volatile("wfi");
}
