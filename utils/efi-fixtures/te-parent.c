/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

extern const uint8_t _binary_te_native_te_start[],_binary_te_native_te_end[];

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
	efi_handle child=NULL;
	uintn_t size=_binary_te_native_te_end-_binary_te_native_te_start;
	efi_status status=system->boot_services->load_image(false,image,NULL,(void*)_binary_te_native_te_start,size,&child);
	if(status!=EFI_SUCCESS)return status;
	status=system->boot_services->start_image(child,NULL,NULL);
	if(status!=EFI_SUCCESS)return status;
	if(system->boot_services->unload_image(child)!=EFI_INVALID_PARAMETER)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI TE buffer LoadImage and StartImage passed\r\n");
}
