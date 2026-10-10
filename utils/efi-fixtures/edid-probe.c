/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"edid-contract.h"

extern const uint8_t _binary_edid_driver_efi_start[],_binary_edid_driver_efi_end[];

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
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
#ifdef EFI_EDID_FIXTURE_UNLOAD
	static const efi_guid marker_guid=EFI_EDID_FIXTURE_GUID;
	efi_edid_fixture_marker*marker=NULL;
	efi_status status=boot->locate_proto(&marker_guid,NULL,(void**)&marker);
	if(status!=EFI_SUCCESS||!marker||marker->signature!=EFI_EDID_FIXTURE_SIGNATURE)return EFI_NOT_FOUND;
	efi_edid_fixture_contract*contract=marker->contract;
	for(unsigned i=0;i<64;i++){
		status=boot->unload_image(contract->driver);
		if(status==EFI_SUCCESS)return boot->free_pool(contract);
		if(status!=EFI_ACCESS_DENIED)return status;
		(void)boot->stall(1000);
	}
	return EFI_TIMEOUT;
#else
	static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	uintn_t count=0;
	efi_handle*handles=NULL;
	efi_status status=boot->locate_handle_buffer(search_by_protocol,&gop_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS||!count)return EFI_NOT_FOUND;
	efi_handle output=handles[0];
	(void)boot->free_pool(handles);
	efi_edid_fixture_contract*contract=NULL;
	status=boot->alloc_pool(efi_bs_data,sizeof(*contract),(void**)&contract);
	if(status!=EFI_SUCCESS)return status;
	memset(contract,0,sizeof(*contract));
	contract->signature=EFI_EDID_FIXTURE_SIGNATURE;
	contract->system=system;
	contract->output=output;
	uintn_t size=(uintn_t)(_binary_edid_driver_efi_end-_binary_edid_driver_efi_start);
	efi_handle driver=NULL;
	status=boot->load_image(false,image,NULL,(void*)_binary_edid_driver_efi_start,size,&driver);
	if(status!=EFI_SUCCESS)return status;
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(driver,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS||!loaded)return EFI_LOAD_ERROR;
	loaded->load_options=contract;
	loaded->load_options_size=sizeof(*contract);
	return boot->start_image(driver,NULL,NULL);
#endif
}
