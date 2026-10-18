/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/memory_attribute.h>
#include"el1-contract.h"

typedef enum memory_context_mode{
	MEMORY_CONTEXT_NORMAL,
	MEMORY_CONTEXT_RESTORED_FAULT,
	MEMORY_CONTEXT_FIRMWARE_FAULT,
	MEMORY_CONTEXT_FOREIGN_FAULT,
	MEMORY_CONTEXT_IMAGE_FAULT,
}memory_context_mode;

#ifndef EFI_MEMORY_CONTEXT_MODE
#define EFI_MEMORY_CONTEXT_MODE MEMORY_CONTEXT_NORMAL
#endif

typedef enum memory_context_geometry{
	CONTEXT_PAGE=4096,
	CONTEXT_ENTRIES=512,
	CONTEXT_LEVELS=4,
	CONTEXT_VALID=1,
	CONTEXT_NEXT=2,
	CONTEXT_RO=1U<<7,
	CONTEXT_MMU=1U<<0,
	CONTEXT_DATA_CACHE=1U<<2,
	CONTEXT_INSTRUCTION_CACHE=1U<<12,
	CONTEXT_RETURN_73=0xd2800920,
}memory_context_geometry;

#define CONTEXT_ADDRESS UINT64_C(0x0000fffffffff000)
#define CONTEXT_XN ((UINT64_C(1)<<53)|(UINT64_C(1)<<54))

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

static __attribute__((used,noinline,noipa)) uintn_t own_constant(void){
	return 37;
}

static void synchronize(uintn_t address){
	__asm__ volatile("dc cvau,%0; dsb ish; ic ivau,%0; dsb ish; isb"::"r"(address):"memory");
}

static void select_root(uint64_t root){
	__asm__ volatile("dsb ishst; msr ttbr0_el1,%0; isb; tlbi vmalle1; dsb ish; isb"::"r"(root):"memory");
}

static void select_control(uint64_t control){
	__asm__ volatile("dsb sy; msr sctlr_el1,%0; isb; tlbi vmalle1; dsb ish; isb"::"r"(control):"memory");
}

static efi_status private_root(uintn_t tables,uint64_t firmware,uintn_t address,uintn_t physical){
	const uint64_t*source=(void*)(uintptr_t)(firmware&CONTEXT_ADDRESS);
	for(unsigned level=0;level<CONTEXT_LEVELS;level++){
		uint64_t*target=(void*)(tables+level*CONTEXT_PAGE);
		memcpy(target,source,CONTEXT_PAGE);
		unsigned index=(address>>(12+9*(CONTEXT_LEVELS-1-level)))&(CONTEXT_ENTRIES-1);
		uint64_t descriptor=target[index];
		if((descriptor&(CONTEXT_VALID|CONTEXT_NEXT))!=(CONTEXT_VALID|CONTEXT_NEXT))return EFI_UNSUPPORTED;
		if(level==CONTEXT_LEVELS-1){
			target[index]=(descriptor&~(CONTEXT_ADDRESS|CONTEXT_RO|CONTEXT_XN))|(physical&CONTEXT_ADDRESS);
			break;
		}
		source=(void*)(uintptr_t)(descriptor&CONTEXT_ADDRESS);
		target[index]=(descriptor&~CONTEXT_ADDRESS)|((tables+(level+1)*CONTEXT_PAGE)&CONTEXT_ADDRESS);
	}
	uint64_t ctr;
	__asm__ volatile("mrs %0,ctr_el0":"=r"(ctr));
	size_t line=4U<<((ctr>>16)&15U);
	for(uintn_t at=tables;at<tables+CONTEXT_LEVELS*CONTEXT_PAGE;at+=line)__asm__ volatile("dc cvac,%0"::"r"(at):"memory");
	__asm__ volatile("dsb ish":::"memory");
	return EFI_SUCCESS;
}

static bool own_code_write(uint64_t control){
	volatile uint32_t*code=(void*)(uintptr_t)own_constant;
	uint32_t original=*code;
	uintn_t(*volatile function)(void)=own_constant;
	if(function()!=37)return false;
	uint64_t disabled=control&~(uint64_t)(CONTEXT_MMU|CONTEXT_DATA_CACHE|CONTEXT_INSTRUCTION_CACHE);
	select_control(disabled);
	*code=CONTEXT_RETURN_73;
	synchronize((uintn_t)code);
	select_control(control);
	bool changed=function()==73;
	select_control(disabled);
	*code=original;
	synchronize((uintn_t)code);
	select_control(control);
	return changed&&function()==37;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	uint64_t firmware,control,tcr;
	__asm__ volatile("mrs %0,ttbr0_el1; mrs %1,sctlr_el1; mrs %2,tcr_el1":"=r"(firmware),"=r"(control),"=r"(tcr));
	if(!(control&CONTEXT_MMU)||(tcr&63)!=16||((tcr>>14)&3))return EFI_UNSUPPORTED;
	if(EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_IMAGE_FAULT){
		*(volatile uint32_t*)(uintptr_t)own_constant=CONTEXT_RETURN_73;
		return EFI_COMPROMISED_DATA;
	}
	const efi_guid guid=EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID;
	efi_memory_attribute_protocol*attributes=NULL;
	if(boot->locate_proto(&guid,NULL,(void**)&attributes)!=EFI_SUCCESS||!attributes)return EFI_NOT_FOUND;
	efi_address tables={0},data={0};
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,CONTEXT_LEVELS,&tables)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(boot->alloc_pages(allocate_any_pages,efi_loader_data,1,&data)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	*(volatile uint32_t*)data.uintn=37;
	if(attributes->set_memory_attributes(attributes,data.uintn,CONTEXT_PAGE,EFI_MEMORY_RO)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	uint64_t flags=0;
	if(attributes->get_memory_attributes(attributes,data.uintn,CONTEXT_PAGE,&flags)!=EFI_SUCCESS||flags!=(EFI_MEMORY_RO|EFI_MEMORY_XP))
		return EFI_COMPROMISED_DATA;
	uintn_t physical=data.uintn,offset=0;
	if(EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_FIRMWARE_FAULT){
		physical=(uintn_t)boot->stall&~(uintn_t)(CONTEXT_PAGE-1);
		offset=(uintn_t)boot->stall&(CONTEXT_PAGE-1);
	}
	if(EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_FOREIGN_FAULT){
		const efi_guid foreign_guid=EFI_EL1_FOREIGN_GUID;
		efi_el1_foreign*foreign=NULL;
		if(boot->locate_proto(&foreign_guid,NULL,(void**)&foreign)!=EFI_SUCCESS||!foreign)return EFI_NOT_FOUND;
		physical=foreign->address&~(uintn_t)(CONTEXT_PAGE-1);
		offset=foreign->address&(CONTEXT_PAGE-1);
	}
	/* The MRS service refreshes the firmware tables after attribute updates. */
	__asm__ volatile("mrs %0,ttbr0_el1":"=r"(firmware));
	efi_status status=private_root(tables.uintn,firmware,data.uintn,physical);
	if(status!=EFI_SUCCESS)return status;
	if(system->con_stdout->output_string(system->con_stdout,L"EFI_OWNERSHIP_PRIVATE_ROOT_READY\r\n")!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	select_root(tables.uintn);
	*(volatile uint32_t*)(data.uintn+offset)=73;
	if(EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_FIRMWARE_FAULT||EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_FOREIGN_FAULT)
		return EFI_COMPROMISED_DATA;
	if(*(volatile uint32_t*)data.uintn!=73)return EFI_COMPROMISED_DATA;
	volatile uint32_t*generated=(void*)(data.uintn+128);
	generated[0]=CONTEXT_RETURN_73;
	generated[1]=UINT32_C(0xd65f03c0);
	synchronize((uintn_t)generated);
	uintn_t(*volatile execute)(void)=(void*)generated;
	if(execute()!=73)return EFI_COMPROMISED_DATA;
	if(system->con_stdout->output_string(system->con_stdout,L"EFI_OWNERSHIP_PRIVATE_ROOT_WRITE_EXEC_PASS\r\n")!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	select_root(firmware);
	if(EFI_MEMORY_CONTEXT_MODE==MEMORY_CONTEXT_RESTORED_FAULT){
		*(volatile uint32_t*)data.uintn=99;
		return EFI_COMPROMISED_DATA;
	}
	if(*(volatile uint32_t*)data.uintn!=73)return EFI_COMPROMISED_DATA;
	if(attributes->get_memory_attributes(attributes,data.uintn,CONTEXT_PAGE,&flags)!=EFI_SUCCESS||flags!=(EFI_MEMORY_RO|EFI_MEMORY_XP))
		return EFI_COMPROMISED_DATA;
	if(attributes->clear_memory_attributes(attributes,data.uintn,CONTEXT_PAGE,EFI_MEMORY_RO)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!own_code_write(control))return EFI_COMPROMISED_DATA;
	if(boot->free_pages(data,1)!=EFI_SUCCESS||boot->free_pages(tables,CONTEXT_LEVELS)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI firmware attributes and caller-owned MMU context probe passed\r\n");
}
