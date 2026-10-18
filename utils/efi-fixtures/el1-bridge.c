/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<efi/efi_spec.h>
#include"el1-contract.h"

typedef enum bridge_kind{
	BRIDGE_NORMAL,
	BRIDGE_SPIN,
	BRIDGE_READONLY_FAULT,
	BRIDGE_FOREIGN_FAULT,
	BRIDGE_VECTOR_FAULT,
}bridge_kind;
#ifndef EFI_EL1_BRIDGE_KIND
#define EFI_EL1_BRIDGE_KIND BRIDGE_NORMAL
#endif

static efi_boot_services*boot;
static efi_allocate_pool original_allocate;
static volatile unsigned allocations,notifications;
static efi_el1_ready ready;

static __attribute__((noinline)) bool stack_depth(void){
	/* UEFI2.11 AArch64 requires at least128KiB, including nested firmware
	 * calls. Touch96KiB here so the former64KiB stack cannot pass. */
	volatile uint8_t bytes[96U*1024];
	for(size_t index=0;index<sizeof(bytes);index+=EFI_EL1_PAGE_SIZE)bytes[index]=(uint8_t)(index/EFI_EL1_PAGE_SIZE);
	bytes[sizeof(bytes)-1]=0x5a;
	for(size_t index=0;index<sizeof(bytes);index+=EFI_EL1_PAGE_SIZE)if(bytes[index]!=(uint8_t)(index/EFI_EL1_PAGE_SIZE))return false;
	return bytes[sizeof(bytes)-1]==0x5a;
}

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

static efi_status allocate_hook(efi_memory_type type,uintn_t size,void**output){
	allocations++;
	return original_allocate(type,size,output);
}

static void efiapi notify(efi_event event,void*context){
	(void)event;
	if(context!=&notifications)return;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,37,&pool)==EFI_SUCCESS&&boot->free_pool(pool)==EFI_SUCCESS)notifications++;
}

efi_status efi_entry(efi_handle handle,efi_system_table*system){
	if(!handle||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	uint64_t level;
	__asm__ volatile("mrs %0,CurrentEL":"=r"(level));
	if(level!=EFI_EL1_CURRENT_EL)return EFI_UNSUPPORTED;
	boot=system->boot_services;
	if(EFI_EL1_BRIDGE_KIND==BRIDGE_VECTOR_FAULT){
		__asm__ volatile("msr vbar_el1,xzr; isb; mov x11,xzr; ldr xzr,[x11]":::"x11","memory");
		return EFI_COMPROMISED_DATA;
	}
	if(EFI_EL1_BRIDGE_KIND==BRIDGE_SPIN){
		system->con_stdout->output_string(system->con_stdout,L"EFI_EL1_SPIN_READY\r\n");
		__asm__ volatile("msr daifset,#15":::"memory");
		__asm__ volatile("mrs %0,CurrentEL; mrs %1,daif":"=r"(ready.current_el),"=r"(ready.daif)::"memory");
		const efi_guid guid=EFI_EL1_READY_GUID;
		efi_handle ready_handle=NULL;
		if(boot->install_proto_interface(&ready_handle,&guid,efi_native_interface,&ready)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
		for(;;)__asm__ volatile("nop");
	}
	uint64_t original;
	__asm__ volatile("mrs %0,sctlr_el1":"=r"(original));
	uint64_t uncached=original&~(uint64_t)(EFI_EL1_SCTLR_M|EFI_EL1_SCTLR_C|EFI_EL1_SCTLR_I);
	if(EFI_EL1_BRIDGE_KIND==BRIDGE_READONLY_FAULT){
		volatile uint32_t*firmware=(void*)(uintptr_t)system->con_stdout->output_string;
		__asm__ volatile("msr sctlr_el1,%0; isb"::"r"(uncached):"memory");
		/* Kernel-provided firmware code keeps its maximum ownership rights
		 * even with guest S1 off. Use console RX code: GetMemoryMap prepares
		 * the core service stubs for the eventual retained-runtime patch. */
		*firmware=UINT32_C(0xd503201f);
		return EFI_COMPROMISED_DATA;
	}
	if(EFI_EL1_BRIDGE_KIND==BRIDGE_FOREIGN_FAULT){
		const efi_guid guid=EFI_EL1_FOREIGN_GUID;
		efi_el1_foreign*foreign=NULL;
		if(boot->locate_proto(&guid,NULL,(void**)&foreign)!=EFI_SUCCESS||!foreign)return EFI_NOT_FOUND;
		uint64_t address=foreign->address;
		__asm__ volatile("msr sctlr_el1,%0; isb"::"r"(uncached):"memory");
		*(volatile uint64_t*)(uintptr_t)address=UINT64_C(0xbad0bad0bad0bad0);
		return EFI_COMPROMISED_DATA;
	}
	if(!stack_depth())return EFI_COMPROMISED_DATA;
	original_allocate=boot->alloc_pool;
	boot->alloc_pool=allocate_hook;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,57,&pool)!=EFI_SUCCESS||allocations!=1)return EFI_DEVICE_ERROR;
	if(boot->free_pool(pool)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	efi_event event=NULL;
	if(boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,notify,(void*)&notifications,&event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(boot->signal_event(event)!=EFI_SUCCESS||notifications!=1||allocations!=2)return EFI_DEVICE_ERROR;
	if(boot->close_event(event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	boot->alloc_pool=original_allocate;
	/* Grow outside the original 1 MiB Runtime, then exercise a real EL1
	 * SCTLR transition and a service HVC while Stage-1 is disabled. */
	efi_address memory={0};
	const uintn_t pages=EFI_EL1_ALLOCATION_PAGES;
	const uintn_t words_per_page=EFI_EL1_PAGE_SIZE/sizeof(uint64_t);
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,pages,&memory)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	volatile uint64_t*words=(void*)(uintptr_t)memory.uintn;
	__asm__ volatile("dsb sy; msr sctlr_el1,%0; isb"::"r"(uncached):"memory");
	words[0]=UINT64_C(0x123456789abcdef0);
	words[pages*words_per_page-1]=UINT64_C(0xfedcba9876543210);
	efi_status stalled=boot->stall(1000);
	__asm__ volatile("dsb sy; msr sctlr_el1,%0; isb"::"r"(original):"memory");
	if(stalled!=EFI_SUCCESS||words[0]!=UINT64_C(0x123456789abcdef0)||words[pages*words_per_page-1]!=UINT64_C(0xfedcba9876543210))
		return EFI_COMPROMISED_DATA;
	if(boot->free_pages(memory,pages)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	system->con_stdout->output_string(system->con_stdout,L"EFI_EL1_BRIDGE_PASS\r\n");
	return EFI_SUCCESS;
}
