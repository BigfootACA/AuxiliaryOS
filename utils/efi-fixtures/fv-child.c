/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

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
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	void*pool=NULL;
	efi_status status=system->boot_services->alloc_pool(efi_bs_data,32,&pool);
	if(status!=EFI_SUCCESS)return status;
	status=system->boot_services->free_pool(pool);
	if(status!=EFI_SUCCESS)return status;
	return system->con_stdout->output_string(system->con_stdout,L"EFI firmware volume extracted application passed\r\n");
}
