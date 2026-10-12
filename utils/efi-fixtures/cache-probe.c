/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum cache_probe_instruction{
	CACHE_PROBE_RETURN_37=0xD28004A0,
	CACHE_PROBE_RETURN_73=0xD2800920,
	CACHE_PROBE_RET=0xD65F03C0,
	CACHE_PROBE_IC_IALLU_X8=0xD5087508,
	CACHE_PROBE_IC_IALLUIS_X8=0xD5087108,
}cache_probe_instruction;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

#ifndef EFI_CACHE_OPERAND_FAULT
static void synchronize(uintn_t address){
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(address):"memory");
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	efi_address allocation={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&allocation);
	if(status!=EFI_SUCCESS)return status;
#ifdef EFI_CACHE_OPERAND_FAULT
	__asm__ volatile("dc cvau, xzr":::"memory");
	return EFI_ABORTED;
#else
	uint64_t ctr,current_el;
	__asm__ volatile("mrs %0, CurrentEL":"=r"(current_el));
	if(current_el!=(UINT64_C(1)<<2))return EFI_DEVICE_ERROR;
	__asm__ volatile("mrs xzr, CurrentEL":::"memory");
	__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
	if(!ctr)return EFI_DEVICE_ERROR;
	__asm__ volatile("mrs xzr, ctr_el0":::"memory");
	volatile uint32_t*code=(void*)allocation.uintn;
	code[0]=CACHE_PROBE_RETURN_37;
	code[1]=CACHE_PROBE_RET;
	synchronize(allocation.uintn);
	uintn_t(*function)(void)=(void*)allocation.uintn;
	if(function()!=37)return EFI_DEVICE_ERROR;
	code[0]=CACHE_PROBE_RETURN_73;
	__asm__ volatile("dc cvac, %0; dc civac, %0"::"r"(allocation.uintn):"memory");
	synchronize(allocation.uintn);
	__asm__ volatile("ic iallu; ic ialluis; dsb ish; isb":::"memory");
	/* SYS aliases may carry an ignored non-XZR operand. An inaccessible
	 * value must neither be dereferenced nor overwritten by the emulator. */
	register uint64_t ignored __asm__("x8")=UINT64_MAX;
	__asm__ volatile(".inst %c1; .inst %c2; dsb ish; isb"
		:"+r"(ignored):"i"(CACHE_PROBE_IC_IALLU_X8),"i"(CACHE_PROBE_IC_IALLUIS_X8):"memory");
	if(ignored!=UINT64_MAX)return EFI_DEVICE_ERROR;
	if(function()!=73)return EFI_DEVICE_ERROR;
	status=boot->free_pages(allocation,1);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI cache maintenance and JIT probe passed\r\n");
#endif
}
