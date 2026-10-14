/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

#define MMU_PROBE_UNSUPPORTED_ISAR1 UINT64_C(0xff000f00fff00fff)

typedef enum mmu_probe_bits{
	MMU_PROBE_ENABLED=1U<<0,
	MMU_PROBE_DATA_CACHE=1U<<2,
	MMU_PROBE_STACK_ALIGN=1U<<3,
	MMU_PROBE_INSTRUCTION_CACHE=1U<<12,
	MMU_PROBE_LOGICAL_EL1=1U<<2,
	MMU_PROBE_AARCH64_LOWER_LEVELS=0x11,
	MMU_PROBE_IDS_SHIFT=36,
	MMU_PROBE_IDS_SYSTEM_TRAP=1,
}mmu_probe_bits;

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

#ifndef EFI_MMU_UNSAFE_ROOT
static uint64_t read_par(void){
	uint64_t value;
	__asm__ volatile("mrs %0, par_el1":"=r"(value));
	return value;
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t level,root,upper,control,tcr,mair;
	__asm__ volatile("mrs %0, CurrentEL":"=r"(level));
	__asm__ volatile("mrs %0, ttbr0_el1":"=r"(root));
	__asm__ volatile("mrs %0, ttbr1_el1":"=r"(upper));
	__asm__ volatile("mrs %0, sctlr_el1":"=r"(control));
	__asm__ volatile("mrs %0, tcr_el1":"=r"(tcr));
	__asm__ volatile("mrs %0, mair_el1":"=r"(mair));
	uint64_t expected=MMU_PROBE_ENABLED|MMU_PROBE_DATA_CACHE|MMU_PROBE_STACK_ALIGN|MMU_PROBE_INSTRUCTION_CACHE;
	if(level!=MMU_PROBE_LOGICAL_EL1||!root||upper||(control&expected)!=expected||(tcr&63U)!=16||!mair)return EFI_DEVICE_ERROR;
	uint64_t features,again;
	/* Winload reads ISAR1 before choosing pointer-authentication setup.
	 * These stateful/system extensions must stay absent from the EL0 CPU. */
	__asm__ volatile("mrs %0,id_aa64isar1_el1; mrs xzr,id_aa64isar1_el1; mrs %1,id_aa64isar1_el1":"=r"(features),"=r"(again));
	if(features!=again||(features&MMU_PROBE_UNSUPPORTED_ISAR1))return EFI_DEVICE_ERROR;
	uint64_t identity,repeated;
	/* Use Winload's exact destination register as well as the XZR encoding. */
	__asm__ volatile(
		"mrs x10,midr_el1; mov %0,x10; mrs xzr,midr_el1; mrs %1,midr_el1"
		:"=r"(identity),"=r"(repeated)::"x10"
	);
	if(!identity||identity!=repeated||identity>>32)return EFI_DEVICE_ERROR;
	uint64_t processor;
	__asm__ volatile(
		"mrs x13,id_aa64pfr0_el1; mov %0,x13; mrs xzr,id_aa64pfr0_el1; mrs %1,id_aa64pfr0_el1"
		:"=r"(processor),"=r"(repeated)::"x13"
	);
	if(processor!=repeated||(processor&UINT64_C(0xffff))!=MMU_PROBE_AARCH64_LOWER_LEVELS||processor>>24)return EFI_DEVICE_ERROR;
	if(((processor>>16)&15U)!=((processor>>20)&15U))return EFI_DEVICE_ERROR;
	uint64_t memory;
	__asm__ volatile(
		"mrs x8,id_aa64mmfr2_el1; mov %0,x8; mrs xzr,id_aa64mmfr2_el1; mrs %1,id_aa64mmfr2_el1"
		:"=r"(memory),"=r"(repeated)::"x8"
	);
	uint64_t id_syndromes=UINT64_C(15)<<MMU_PROBE_IDS_SHIFT;
	if(memory!=repeated||(memory&~id_syndromes)||(memory>>MMU_PROBE_IDS_SHIFT)>MMU_PROBE_IDS_SYSTEM_TRAP)return EFI_DEVICE_ERROR;
#ifdef EFI_MMU_UNSAFE_ROOT
	__asm__ volatile("msr ttbr0_el1, xzr; isb":::"memory");
	return EFI_ABORTED;
#else
	uint64_t original=*(volatile uint64_t*)(uintn_t)root;
	if(!(original&1))return EFI_DEVICE_ERROR;
	efi_address page={0};
	efi_status status=system->boot_services->alloc_pages(allocate_any_pages,efi_loader_data,1,&page);
	if(status!=EFI_SUCCESS)return status;
	__asm__ volatile("at s1e1r, %0; isb"::"r"(page.uintn):"memory");
	uint64_t par=read_par();
	if((par&1)||(par&UINT64_C(0x0000fffffffff000))!=page.uintn)return EFI_DEVICE_ERROR;
	__asm__ volatile("at s1e1w, %0; isb"::"r"(page.uintn):"memory");
	if(read_par()&1)return EFI_DEVICE_ERROR;
	__asm__ volatile("at s1e0r, %0; isb"::"r"(page.uintn):"memory");
	if(!(read_par()&1))return EFI_DEVICE_ERROR;
	uint64_t disabled=control&~(uint64_t)MMU_PROBE_ENABLED;
	__asm__ volatile("msr sctlr_el1, %0; isb"::"r"(disabled):"memory");
	__asm__ volatile("at s1e1r, %0; isb"::"r"(page.uintn):"memory");
	if((read_par()&1)||(read_par()&UINT64_C(0x0000fffffffff000))!=page.uintn)return EFI_DEVICE_ERROR;
	__asm__ volatile("msr sctlr_el1, %0; tlbi vmalle1is; dsb ish; isb"::"r"(control):"memory");
	__asm__ volatile(
		"msr ttbr0_el1, %0; msr ttbr1_el1, %1; msr tcr_el1, %2; msr mair_el1, %3; isb"
		::"r"(root),"r"(upper),"r"(tcr),"r"(mair):"memory"
	);
	status=system->boot_services->free_pages(page,1);
	if(status!=EFI_SUCCESS)return status;
	__asm__ volatile("at s1e1r, %0; isb"::"r"(page.uintn):"memory");
	par=read_par();
	if((par&1)||(par&UINT64_C(0x0000fffffffff000))!=page.uintn)return EFI_DEVICE_ERROR;
	if(system->boot_services->free_pages(page,1)!=EFI_NOT_FOUND)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI logical EL1 MMU and ownership probe passed\r\n");
#endif
}
