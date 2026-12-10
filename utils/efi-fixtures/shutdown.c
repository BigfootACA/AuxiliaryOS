/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

void*memcpy(void*destination,const void*source,size_t size){
	uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t index=0;index<size;index++)output[index]=input[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	uint8_t*output=destination;
	for(size_t index=0;index<size;index++)output[index]=(uint8_t)value;
	return destination;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->runtime_services)return EFI_LOAD_ERROR;
	system->runtime_services->reset_system(RESET_SHUTDOWN,EFI_SUCCESS,0,NULL);
	return EFI_DEVICE_ERROR;
}
