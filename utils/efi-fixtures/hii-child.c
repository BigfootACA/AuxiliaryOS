/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hii-contract.h"

#ifndef EFI_HII_FIXTURE_KIND
#define EFI_HII_FIXTURE_KIND EFI_HII_FIXTURE_APP
#endif

static efi_hii_fixture_contract*contract;

void*memcpy(void*dest,const void*src,size_t size){
	volatile uint8_t*d=dest;
	const uint8_t*s=src;
	for(size_t i=0;i<size;i++)d[i]=s[i];
	return dest;
}

void*memset(void*dest,int value,size_t size){
	volatile uint8_t*d=dest;
	for(size_t i=0;i<size;i++)d[i]=(uint8_t)value;
	return dest;
}

static efi_status unload(efi_handle image){
	if(contract){
		if(image!=contract->image)return EFI_INVALID_PARAMETER;
		contract->unloads++;
	}
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	static const efi_guid hii_guid=EFI_HII_PACKAGE_LIST_PROTOCOL_GUID;
	static const efi_guid expected_guid=EFI_HII_FIXTURE_LIST_GUID;
	if(!system||!system->boot_services)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	efi_loaded_image_protocol*loaded=NULL;
	efi_hii_package_list_protocol*list=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||
		boot->handle_proto(image,&hii_guid,(void**)&list)!=EFI_SUCCESS||!list)return EFI_NOT_FOUND;
	if(list->length!=EFI_HII_FIXTURE_LIST_LENGTH)return EFI_COMPROMISED_DATA;
	const uint8_t*actual=(void*)&list->guid,*expected=(void*)&expected_guid;
	for(unsigned i=0;i<sizeof(expected_guid);i++)if(actual[i]!=expected[i])return EFI_COMPROMISED_DATA;
	uintn_t base=(uintn_t)loaded->image_base,address=(uintn_t)list;
	if(address<base||address-base>loaded->image_size||list->length>loaded->image_size-(address-base))return EFI_COMPROMISED_DATA;
	uint32_t marker=0;
	memcpy(&marker,(uint8_t*)list+sizeof(*list)+sizeof(efi_hii_guid_package_hdr),sizeof(marker));
	if(marker!=EFI_HII_FIXTURE_MARKER)return EFI_COMPROMISED_DATA;
	if(boot->free_pool(list)!=EFI_INVALID_PARAMETER)return EFI_COMPROMISED_DATA;
	if(loaded->load_options_size==sizeof(*contract)){
		contract=loaded->load_options;
		if(!contract||contract->image!=image||contract->resource!=list)return EFI_COMPROMISED_DATA;
		contract->entries++;
	}
	if(EFI_HII_FIXTURE_KIND==EFI_HII_FIXTURE_DRIVER)loaded->unload=unload;
	return system->con_stdout->output_string(system->con_stdout,L"EFI native HII resource verified\r\n");
}
