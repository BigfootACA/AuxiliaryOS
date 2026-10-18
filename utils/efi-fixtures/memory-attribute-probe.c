/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/memory_attribute.h>

typedef enum memory_probe_mode{
	MEMORY_PROBE_NORMAL,
	MEMORY_PROBE_RO_FAULT,
	MEMORY_PROBE_NX_FAULT,
	MEMORY_PROBE_RP_FAULT,
}memory_probe_mode;

#ifndef EFI_MEMORY_PROBE_MODE
#define EFI_MEMORY_PROBE_MODE MEMORY_PROBE_NORMAL
#endif

typedef enum memory_probe_instruction{
	MEMORY_PROBE_RETURN_37=0xD28004A0,
	MEMORY_PROBE_RETURN_73=0xD2800920,
	MEMORY_PROBE_RETURN=0xD65F03C0,
}memory_probe_instruction;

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

static efi_set_memory_attributes original_set;
static unsigned patch_calls;

static efi_status efiapi patched_set(efi_memory_attribute_protocol*this,uint64_t address,uint64_t size,uint64_t attributes){
	patch_calls++;
	return original_set(this,address,size,attributes);
}

static void synchronize(uintn_t address){
	__asm__ volatile("dc cvau, %0; dsb ish; ic ivau, %0; dsb ish; isb"::"r"(address):"memory");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	const efi_guid guid=EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID;
	efi_memory_attribute_protocol*protocol=NULL;
	efi_boot_services*boot=system->boot_services;
	if(boot->locate_proto(&guid,NULL,(void**)&protocol)!=EFI_SUCCESS||!protocol)return EFI_NOT_FOUND;
	efi_address address={0};
	if(boot->alloc_pages(allocate_any_pages,efi_loader_code,2,&address)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	volatile uint32_t*code=(void*)address.uintn;
	code[0]=MEMORY_PROBE_RETURN_37;
	code[1]=MEMORY_PROBE_RETURN;
	synchronize(address.uintn);
	uintn_t(*function)(void)=(void*)address.uintn;
	uint64_t attributes=UINT64_MAX;
	if(protocol->get_memory_attributes(protocol,address.uintn,8192,&attributes)!=EFI_SUCCESS||attributes)return EFI_DEVICE_ERROR;
	if(EFI_MEMORY_PROBE_MODE==MEMORY_PROBE_RP_FAULT){
		if(protocol->set_memory_attributes(protocol,address.uintn,4096,EFI_MEMORY_RP|EFI_MEMORY_RO|EFI_MEMORY_XP)!=EFI_SUCCESS)
			return EFI_DEVICE_ERROR;
		__asm__ volatile("ldr wzr, [%0]"::"r"(address.uintn):"memory");
		return EFI_COMPROMISED_DATA;
	}
	if(protocol->set_memory_attributes(protocol,address.uintn,4096,EFI_MEMORY_RO)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(EFI_MEMORY_PROBE_MODE==MEMORY_PROBE_RO_FAULT){
		code[0]=MEMORY_PROBE_RETURN_73;
		return EFI_COMPROMISED_DATA;
	}
	if(function()!=37)return EFI_COMPROMISED_DATA;
	if(protocol->set_memory_attributes(protocol,address.uintn+4096,4096,EFI_MEMORY_XP)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(protocol->get_memory_attributes(protocol,address.uintn,8192,&attributes)!=EFI_NO_MAPPING)return EFI_COMPROMISED_DATA;
	if(protocol->set_memory_attributes(protocol,address.uintn,8192,EFI_MEMORY_XP)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(EFI_MEMORY_PROBE_MODE==MEMORY_PROBE_NX_FAULT){
		(void)function();
		return EFI_COMPROMISED_DATA;
	}
	if(protocol->clear_memory_attributes(protocol,address.uintn,8192,EFI_MEMORY_RO)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(protocol->get_memory_attributes(protocol,address.uintn,8192,&attributes)!=EFI_SUCCESS||attributes!=EFI_MEMORY_XP)
		return EFI_COMPROMISED_DATA;
	if(protocol->clear_memory_attributes(protocol,address.uintn,4096,EFI_MEMORY_XP)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	code[0]=MEMORY_PROBE_RETURN_73;
	synchronize(address.uintn);
	original_set=protocol->set_memory_attributes;
	protocol->set_memory_attributes=patched_set;
	efi_status status=protocol->set_memory_attributes(protocol,address.uintn,4096,EFI_MEMORY_RO);
	protocol->set_memory_attributes=original_set;
	if(status!=EFI_SUCCESS||patch_calls!=1||function()!=73)return EFI_COMPROMISED_DATA;
	if(
		protocol->get_memory_attributes(NULL,address.uintn,4096,&attributes)!=EFI_INVALID_PARAMETER||
		protocol->get_memory_attributes(protocol,address.uintn,0,&attributes)!=EFI_INVALID_PARAMETER||
		protocol->get_memory_attributes(protocol,address.uintn,4096,NULL)!=EFI_INVALID_PARAMETER||
		protocol->set_memory_attributes(protocol,address.uintn,4096,EFI_MEMORY_WB)!=EFI_INVALID_PARAMETER||
		protocol->set_memory_attributes(protocol,(uintn_t)protocol,4096,EFI_MEMORY_RO)!=EFI_ACCESS_DENIED
	)return EFI_COMPROMISED_DATA;
	status=boot->free_pages(address,2);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI memory attribute permissions and native ABI probe passed\r\n");
}
