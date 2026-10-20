/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/memory_attribute.h>
#include<te.h>

static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static volatile uint64_t initialized=UINT64_C(0xa73d1269e0648b25);
static volatile uint64_t*volatile relocated=&initialized;
static volatile uint64_t zeroed[64];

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

efi_status efi_entry(efi_handle image,efi_system_table*system){
	efi_loaded_image_protocol*loaded=NULL;
	if(system->boot_services->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_NOT_FOUND;
	const te_image_header*header=loaded->image_base;
	if(header->signature!=TE_IMAGE_SIGNATURE||header->image_base+header->stripped_size-sizeof(*header)!=(uintn_t)header)
		return EFI_COMPROMISED_DATA;
	if(*relocated!=UINT64_C(0xa73d1269e0648b25)||relocated!=&initialized)return EFI_LOAD_ERROR;
	for(unsigned i=0;i<64;i++)if(zeroed[i])return EFI_LOAD_ERROR;
	zeroed[63]=*relocated;
	if(zeroed[63]!=UINT64_C(0xa73d1269e0648b25))return EFI_WRITE_PROTECTED;
	const efi_guid attribute_guid=EFI_MEMORY_ATTRIBUTE_PROTOCOL_GUID;
	efi_memory_attribute_protocol*attributes=NULL;
	uint64_t actual=0;
	if(system->boot_services->locate_proto(&attribute_guid,NULL,(void**)&attributes)!=EFI_SUCCESS)return EFI_NOT_FOUND;
	if(attributes->get_memory_attributes(attributes,(uintn_t)header,sizeof(*header),&actual)!=EFI_SUCCESS||
		(actual&(EFI_MEMORY_RO|EFI_MEMORY_XP))!=(EFI_MEMORY_RO|EFI_MEMORY_XP))return EFI_ACCESS_DENIED;
	if(attributes->get_memory_attributes(attributes,(uintn_t)efi_entry,4,&actual)!=EFI_SUCCESS||
		!(actual&EFI_MEMORY_RO)||(actual&EFI_MEMORY_XP))return EFI_ACCESS_DENIED;
	if(attributes->get_memory_attributes(attributes,(uintn_t)&initialized,sizeof(initialized),&actual)!=EFI_SUCCESS||
		!(actual&EFI_MEMORY_XP)||(actual&EFI_MEMORY_RO))return EFI_ACCESS_DENIED;
	void*pool=NULL;
	if(system->boot_services->alloc_pool(efi_bs_data,64,&pool)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(system->boot_services->free_pool(pool)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	return system->con_stdout->output_string(system->con_stdout,L"EFI TE native relocation and page geometry passed\r\n");
}
