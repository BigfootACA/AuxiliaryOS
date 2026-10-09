/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"discovery-contract.h"

extern const uint8_t _binary_discovery_driver_efi_start[],_binary_discovery_driver_efi_end[];

static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid marker_guid=EFI_DISCOVERY_PROTOCOL_GUID;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static void output_hex(efi_system_table*system,uint64_t value){
	static const char16 digits[]=L"0123456789abcdef";
	char16 text[19]={L'0',L'x'};
	for(unsigned i=0;i<16;i++)text[2+i]=digits[(value>>(60-i*4))&15];
	(void)system->con_stdout->output_string(system->con_stdout,text);
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	efi_boot_services*boot=system->boot_services;
	discovery_contract*contract=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,sizeof(*contract),(void**)&contract);
	if(status!=EFI_SUCCESS)return status;
	memset(contract,0,sizeof(*contract));
	contract->signature=EFI_DISCOVERY_CONTRACT_SIGNATURE;
	contract->system=system;
	contract->wanted_volumes=1;
	contract->last_status=EFI_NOT_READY;
	uintn_t size=(uintn_t)(_binary_discovery_driver_efi_end-_binary_discovery_driver_efi_start);
	status=boot->load_image(false,image,NULL,(void*)_binary_discovery_driver_efi_start,size,&contract->image);
	if(status!=EFI_SUCCESS)goto failed;
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(contract->image,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS||!loaded){
		if(status==EFI_SUCCESS)status=EFI_COMPROMISED_DATA;
		goto failed;
	}
	loaded->load_options=contract;
	loaded->load_options_size=sizeof(*contract);
	status=boot->start_image(contract->image,NULL,NULL);
	if(status!=EFI_SUCCESS)goto failed;
	discovery_marker_protocol*marker=NULL;
	status=boot->handle_proto(contract->image,&marker_guid,(void**)&marker);
	if(status!=EFI_SUCCESS||!marker||marker->signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE||marker->contract!=contract||
		marker->image!=contract->image||marker->event!=contract->notify_event){
		if(status==EFI_SUCCESS)status=EFI_COMPROMISED_DATA;
		goto failed;
	}
	return system->con_stdout->output_string(system->con_stdout,L"EFI discovery producer passed\r\n");
failed:
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI discovery producer failed: status ");
	output_hex(system,status);
	(void)system->con_stdout->output_string(system->con_stdout,L"\r\n");
	if(!contract->image||boot->unload_image(contract->image)==EFI_SUCCESS)(void)boot->free_pool(contract);
	return status;
}
