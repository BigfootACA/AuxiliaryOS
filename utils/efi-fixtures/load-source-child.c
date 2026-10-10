/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"load-source-contract.h"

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

efi_status efi_entry(efi_handle image,efi_system_table*system){
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(!image||!system||system->boot_services->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)
		return EFI_LOAD_ERROR;
	if(loaded->load_options_size!=sizeof(efi_source_child_contract)||!loaded->load_options)return EFI_COMPROMISED_DATA;
	efi_source_child_contract*contract=loaded->load_options;
	if(contract->signature!=EFI_SOURCE_CONTRACT_SIGNATURE||loaded->parent_handle!=contract->parent||loaded->device_handle!=contract->device||
		!loaded->file_path||!loaded->image_base||!loaded->image_size)return EFI_COMPROMISED_DATA;
	const uint8_t*path=(const void*)loaded->file_path;
	for(uintn_t i=0;i<contract->path_size;i++)if(path[i]!=contract->path[i])return EFI_COMPROMISED_DATA;
	contract->entries++;
	return EFI_WARN_STALE_DATA;
}
