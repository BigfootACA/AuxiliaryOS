/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>
#include"nv-fault.h"
#include"el1-contract.h"

typedef enum nv_fixture_kind{
	NV_FIXTURE_FAULT_BANK,
	NV_FIXTURE_SPIN,
	NV_FIXTURE_READONLY,
	NV_FIXTURE_VECTOR,
	NV_FIXTURE_FOREIGN,
}nv_fixture_kind;

typedef enum nv_exception_constant{
	NV_EXCEPTION_DATA_ABORT_CURRENT=0x25,
	NV_EXCEPTION_EL2T=8,
	NV_EXCEPTION_EL2H=9,
}nv_exception_constant;
#ifndef EFI_NV_FIXTURE_KIND
#define EFI_NV_FIXTURE_KIND NV_FIXTURE_FAULT_BANK
#endif

#define NV_LOWER_ESR UINT64_C(0x96000007)
#define NV_LOWER_FAR UINT64_C(0x12345678)
nv_fault_observation nv_observation;
static efi_el1_ready ready;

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

static efi_status fault_banks(efi_system_table*system){
	efi_address stack={0};
	efi_boot_services*boot=system->boot_services;
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,2,&stack);
	if(status)return status;
	uint64_t esr1,far1,spsr2,elr2,esr2,far2;
	__asm__ volatile("mrs %0,esr_el1; mrs %1,far_el1; mrs %2,spsr_el2; mrs %3,elr_el2; mrs %4,esr_el2; mrs %5,far_el2"
		:"=r"(esr1),"=r"(far1),"=r"(spsr2),"=r"(elr2),"=r"(esr2),"=r"(far2));
	__asm__ volatile("msr esr_el1,%0; msr far_el1,%1"::"r"(NV_LOWER_ESR),"r"(NV_LOWER_FAR):"memory");
	efi_nv_fault_roundtrip(stack.uintn+2*EFI_EL1_PAGE_SIZE);
	uint64_t lower_esr,lower_far,level;
	__asm__ volatile("mrs %0,esr_el1; mrs %1,far_el1; mrs %2,CurrentEL":"=r"(lower_esr),"=r"(lower_far),"=r"(level));
	__asm__ volatile("msr esr_el1,%0; msr far_el1,%1; msr spsr_el2,%2; msr elr_el2,%3; msr esr_el2,%4; msr far_el2,%5"
		::"r"(esr1),"r"(far1),"r"(spsr2),"r"(elr2),"r"(esr2),"r"(far2):"memory");
	bool valid=nv_observation.count==2&&level==NV_FAULT_LEVEL&&lower_esr==NV_LOWER_ESR&&lower_far==NV_LOWER_FAR;
	for(unsigned i=0;i<2;i++)valid=valid&&(nv_observation.esr[i]>>26)==NV_EXCEPTION_DATA_ABORT_CURRENT&&!nv_observation.far[i]&&
		(nv_observation.spsr[i]&15)==(i?NV_EXCEPTION_EL2T:NV_EXCEPTION_EL2H)&&nv_observation.stack[i]==nv_observation.stack[0];
	valid=valid&&nv_observation.elr[0]==(uintptr_t)efi_nv_fault_h&&nv_observation.elr[1]==(uintptr_t)efi_nv_fault_t;
	if(boot->free_pages(stack,2)!=EFI_SUCCESS)valid=false;
	if(!valid)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI_NV_FAULT_BANK_PASS: EL2h/EL2t faults, ERET and independent EL1 ESR/FAR\r\n");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t level,control;
	__asm__ volatile("mrs %0,CurrentEL; mrs %1,sctlr_el2":"=r"(level),"=r"(control));
	if(level!=NV_FAULT_LEVEL)return EFI_UNSUPPORTED;
	uint64_t mpidr,virtual_mpidr;
	__asm__ volatile("mrs %0,mpidr_el1; mrs %1,vmpidr_el2":"=r"(mpidr),"=r"(virtual_mpidr));
	if(mpidr!=virtual_mpidr)return EFI_DEVICE_ERROR;
	efi_boot_services*boot=system->boot_services;
	if(EFI_NV_FIXTURE_KIND==NV_FIXTURE_SPIN){
		const efi_guid guid=EFI_EL1_READY_GUID;
		efi_handle handle=NULL;
		__asm__ volatile("msr daifset,#15; mrs %0,daif":"=r"(ready.daif)::"memory");
		ready.current_el=level;
		if(boot->install_proto_interface(&handle,&guid,efi_native_interface,&ready))return EFI_DEVICE_ERROR;
		for(;;)__asm__ volatile("yield");
	}
	if(EFI_NV_FIXTURE_KIND==NV_FIXTURE_VECTOR){
		__asm__ volatile("msr vbar_el2,xzr; isb; mov x11,xzr; ldr xzr,[x11]":::"x11","memory");
		return EFI_COMPROMISED_DATA;
	}
	if(EFI_NV_FIXTURE_KIND==NV_FIXTURE_READONLY||EFI_NV_FIXTURE_KIND==NV_FIXTURE_FOREIGN){
		uint64_t address=(uintptr_t)system->con_stdout->output_string;
		if(EFI_NV_FIXTURE_KIND==NV_FIXTURE_FOREIGN){
			const efi_guid guid=EFI_EL1_FOREIGN_GUID;
			efi_el1_foreign*foreign=NULL;
			if(boot->locate_proto(&guid,NULL,(void**)&foreign)!=EFI_SUCCESS||!foreign)return EFI_NOT_FOUND;
			address=foreign->address;
		}
		control&=~(uint64_t)(EFI_EL1_SCTLR_M|EFI_EL1_SCTLR_C|EFI_EL1_SCTLR_I);
		__asm__ volatile("dsb sy; msr sctlr_el2,%0; isb"::"r"(control):"memory");
		*(volatile uint64_t*)(uintptr_t)address=UINT64_C(0xbad0bad0bad0bad0);
		return EFI_COMPROMISED_DATA;
	}
	return fault_banks(system);
}
