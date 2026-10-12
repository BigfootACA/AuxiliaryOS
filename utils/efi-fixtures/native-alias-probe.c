/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

typedef enum alias_probe_kind{
	ALIAS_PROBE_SUCCESS,
	ALIAS_PROBE_WRITE_DENIED,
	ALIAS_PROBE_FOREIGN_BACKING,
	ALIAS_PROBE_RELEASED_BACKING,
}alias_probe_kind;

typedef enum alias_descriptor_bits{
	ALIAS_DESCRIPTOR_VALID=1,
	ALIAS_DESCRIPTOR_TABLE=2,
	ALIAS_DESCRIPTOR_READ_ONLY=1U<<7,
	ALIAS_DESCRIPTOR_SHAREABLE=3U<<8,
	ALIAS_DESCRIPTOR_ACCESS=1U<<10,
	ALIAS_DESCRIPTOR_PXN=UINT64_C(1)<<53,
	ALIAS_DESCRIPTOR_UXN=UINT64_C(1)<<54,
	ALIAS_INSTRUCTION_RETURN_37=0xD28004A0,
	ALIAS_INSTRUCTION_RET=0xD65F03C0,
}alias_descriptor_bits;

#define ALIAS_VIRTUAL_BASE UINT64_C(0x100000000)
#define ALIAS_PAGE_SIZE 4096U
#define ALIAS_TABLE_PAGES 4U
#define ALIAS_PHYSICAL_MASK UINT64_C(0x0000fffffffff000)
#ifndef EFI_ALIAS_PROBE_KIND
#define EFI_ALIAS_PROBE_KIND ALIAS_PROBE_SUCCESS
#endif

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

static uint32_t checksum(const uint8_t*data,size_t size){
	uint32_t crc=UINT32_MAX;
	for(size_t i=0;i<size;i++){
		crc^=data[i];
		for(unsigned bit=0;bit<8;bit++)crc=(crc>>1)^((crc&1)?UINT32_C(0xedb88320):0);
	}
	return ~crc;
}

static void invalidate(void){
	__asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb":::"memory");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_INVALID_PARAMETER;
	efi_boot_services*boot=system->boot_services;
	efi_address tables={0},data={0},code={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,ALIAS_TABLE_PAGES,&tables);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,2,&data);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&code);
	if(status!=EFI_SUCCESS)return status;
	uint64_t original;
	__asm__ volatile("mrs %0, ttbr0_el1":"=r"(original));
	volatile uint64_t*root=(void*)tables.uintn;
	volatile uint64_t*level1=(void*)(tables.uintn+ALIAS_PAGE_SIZE);
	volatile uint64_t*level2=(void*)(tables.uintn+2*ALIAS_PAGE_SIZE);
	volatile uint64_t*level3=(void*)(tables.uintn+3*ALIAS_PAGE_SIZE);
	const uint64_t*firmware=(void*)(uintn_t)(original&ALIAS_PHYSICAL_MASK);
	memcpy((void*)root,firmware,ALIAS_PAGE_SIZE);
	const uint64_t*firmware_level1=(void*)(uintn_t)(root[0]&ALIAS_PHYSICAL_MASK);
	memcpy((void*)level1,firmware_level1,ALIAS_PAGE_SIZE);
	root[0]=(tables.uintn+ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	level1[ALIAS_VIRTUAL_BASE>>30]=(tables.uintn+2*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	level2[0]=(tables.uintn+3*ALIAS_PAGE_SIZE)|ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE;
	uint64_t leaf=ALIAS_DESCRIPTOR_VALID|ALIAS_DESCRIPTOR_TABLE|ALIAS_DESCRIPTOR_ACCESS|ALIAS_DESCRIPTOR_SHAREABLE;
	level3[0]=data.uintn|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	level3[1]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	level3[2]=code.uintn|leaf|ALIAS_DESCRIPTOR_READ_ONLY;
	uint64_t*physical=(void*)data.uintn;
	physical[0]=UINT64_C(0x123456789abcdef0);
	physical[ALIAS_PAGE_SIZE/sizeof(*physical)]=UINT64_C(0xfedcba9876543210);
	volatile uint32_t*instructions=(void*)code.uintn;
	instructions[0]=ALIAS_INSTRUCTION_RETURN_37;
	instructions[1]=ALIAS_INSTRUCTION_RET;
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(code.uintn):"memory");
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_WRITE_DENIED)level3[0]|=ALIAS_DESCRIPTOR_READ_ONLY;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_FOREIGN_BACKING)level3[0]=UINT64_C(0x40000000)|leaf;
	__asm__ volatile("msr ttbr0_el1, %0; isb"::"r"(tables.uintn):"memory");
	invalidate();
	volatile uint64_t*alias=(void*)(uintn_t)ALIAS_VIRTUAL_BASE;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_WRITE_DENIED){
		*alias=0;
		return EFI_ABORTED;
	}
	if(*alias!=UINT64_C(0x123456789abcdef0))return EFI_DEVICE_ERROR;
	if(EFI_ALIAS_PROBE_KIND==ALIAS_PROBE_RELEASED_BACKING){
		status=boot->free_pages(data,2);
		if(status!=EFI_SUCCESS)return status;
		(void)*alias;
		return EFI_ABORTED;
	}
	*alias=UINT64_C(0x1122334455667788);
	if(physical[0]!=*alias)return EFI_DEVICE_ERROR;
	uint32_t crc=0;
	status=boot->calculate_crc32((void*)(uintn_t)ALIAS_VIRTUAL_BASE,sizeof(*alias),&crc);
	if(status!=EFI_SUCCESS||crc!=checksum((void*)physical,sizeof(*alias)))return EFI_DEVICE_ERROR;
	uintn_t(*function)(void)=(void*)(uintn_t)(ALIAS_VIRTUAL_BASE+2*ALIAS_PAGE_SIZE);
	if(function()!=37)return EFI_DEVICE_ERROR;
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(ALIAS_VIRTUAL_BASE+2*ALIAS_PAGE_SIZE):"memory");
	level3[0]=(data.uintn+ALIAS_PAGE_SIZE)|leaf|ALIAS_DESCRIPTOR_PXN|ALIAS_DESCRIPTOR_UXN;
	invalidate();
	if(*alias!=UINT64_C(0xfedcba9876543210))return EFI_DEVICE_ERROR;
	__asm__ volatile("msr ttbr0_el1, %0; isb"::"r"(original):"memory");
	invalidate();
	status=boot->free_pages(code,1);
	if(status==EFI_SUCCESS)status=boot->free_pages(data,2);
	if(status==EFI_SUCCESS)status=boot->free_pages(tables,ALIAS_TABLE_PAGES);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI native code/data alias, service copy and TLBI remap passed\r\n");
}
