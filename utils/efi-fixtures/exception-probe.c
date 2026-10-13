/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include"exception-observation.h"

typedef enum exception_probe_kind{
	EXCEPTION_PROBE_RECOVER,
	EXCEPTION_PROBE_FOREIGN_VECTOR,
	EXCEPTION_PROBE_BAD_RETURN,
}exception_probe_kind;

#ifndef EFI_EXCEPTION_PROBE_KIND
#define EFI_EXCEPTION_PROBE_KIND EXCEPTION_PROBE_RECOVER
#endif

volatile exception_observation efi_exception_observation;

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

static void vector(uintn_t page,unsigned offset,uintn_t handler){
	memcpy((void*)(page+offset),efi_exception_vector_template,EXCEPTION_VECTOR_BYTES);
	*(volatile uint64_t*)(page+offset+EXCEPTION_VECTOR_HANDLER)=handler;
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(page+offset):"memory");
}

static bool unsupported_firmware_call(bool hypervisor){
	register uint64_t result __asm__("x0")=UINT64_C(0xc3000001);
	register uint64_t first __asm__("x1")=UINT64_C(0x123456789abcdef0);
	register uint64_t second __asm__("x2")=1;
	register uint64_t third __asm__("x3")=UINT64_C(0x13579bdf);
	if(hypervisor)__asm__ volatile("hvc #0":"+r"(result),"+r"(first),"+r"(second),"+r"(third)::"memory");
	else __asm__ volatile("smc #0":"+r"(result),"+r"(first),"+r"(second),"+r"(third)::"memory");
	return result==UINT64_MAX&&first==UINT64_C(0x123456789abcdef0)&&second==1&&third==UINT64_C(0x13579bdf);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t original,observed;
	__asm__ volatile("mrs %0, vbar_el1":"=r"(original));
	__asm__ volatile("mrs %0, tpidr_el1":"=r"(observed));
	if(original||observed)return EFI_DEVICE_ERROR;
	if(EFI_EXCEPTION_PROBE_KIND==EXCEPTION_PROBE_FOREIGN_VECTOR){
		uint64_t foreign=UINT64_C(0xffff000000000000);
		__asm__ volatile("msr vbar_el1, %0; isb"::"r"(foreign):"memory");
		return EFI_ABORTED;
	}
	if(EFI_EXCEPTION_PROBE_KIND==EXCEPTION_PROBE_BAD_RETURN){
		uint64_t bad_mode=UINT64_C(8),foreign=UINT64_C(0xffff000000000000);
		__asm__ volatile("msr spsr_el1, %0; msr elr_el1, %1; eret"::"r"(bad_mode),"r"(foreign):"memory");
		return EFI_ABORTED;
	}
	uint64_t token=UINT64_C(0x123456789abcdef0);
	__asm__ volatile("msr tpidr_el1, %0; mrs %1, tpidr_el1":"+r"(token),"=r"(observed)::"memory");
	if(token!=observed)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr daifset, #15; mrs %0, daif":"=r"(observed)::"memory");
	if(observed!=(UINT64_C(15)<<6))return EFI_DEVICE_ERROR;
	if(system->boot_services->stall(10000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr daifclr, #15; mrs %0, daif":"=r"(observed)::"memory");
	if(observed)return EFI_DEVICE_ERROR;
	efi_address page={0},stack={0};
	efi_status status=system->boot_services->alloc_pages(allocate_any_pages,efi_loader_code,1,&page);
	if(status!=EFI_SUCCESS)return status;
	status=system->boot_services->alloc_pages(allocate_any_pages,efi_loader_data,4,&stack);
	if(status!=EFI_SUCCESS)return status;
	vector(page.uintn,0,(uintn_t)efi_exception_handler);
	vector(page.uintn,0x200,(uintn_t)efi_exception_handler);
	__asm__ volatile("msr vbar_el1, %0; isb"::"r"(page.uintn):"memory");
	if(!unsupported_firmware_call(false)||!unsupported_firmware_call(true)||efi_exception_observation.count)return EFI_DEVICE_ERROR;
	__asm__ volatile("brk #0x43":::"memory");
	if(efi_exception_observation.count!=1||(efi_exception_observation.syndrome>>26)!=0x3c)return EFI_DEVICE_ERROR;
	__asm__ volatile(".inst 0":::"memory");
	if(efi_exception_observation.count!=2||(efi_exception_observation.syndrome>>26))return EFI_DEVICE_ERROR;
	__asm__ volatile("mov x16, xzr; ldr xzr,[x16]":::"x16","memory");
	if(efi_exception_observation.count!=3||(efi_exception_observation.syndrome>>26)!=0x25||efi_exception_observation.address)return EFI_DEVICE_ERROR;
	uintn_t alternate=stack.uintn+4*4096;
	__asm__ volatile(
		"msr sp_el0, %0; msr spsel, #0; brk #0x44; msr spsel, #1"
		::"r"(alternate):"memory"
	);
	if(efi_exception_observation.count!=4||(efi_exception_observation.syndrome>>26)!=0x3c)return EFI_DEVICE_ERROR;
	__asm__ volatile("mrs %0, spsel":"=r"(observed));
	if(observed!=1)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr vbar_el1, xzr; msr tpidr_el1, xzr; isb":::"memory");
	status=system->boot_services->free_pages(stack,4);
	if(status!=EFI_SUCCESS)return status;
	status=system->boot_services->free_pages(page,1);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI thread registers and recovered exception vectors passed\r\n");
}
