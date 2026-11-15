/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>

void*memcpy(void*dest,const void*src,size_t size){
	unsigned char*output=dest;
	const unsigned char*input=src;
	for(size_t index=0;index<size;index++)output[index]=input[index];
	return dest;
}

void*memset(void*dest,int value,size_t size){
	unsigned char*output=dest;
	for(size_t index=0;index<size;index++)output[index]=(unsigned char)value;
	return dest;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	static const char16 text[]=L"UEFI-APP-EXIT";
	void*exit_data=NULL;
	efi_status status=system->boot_services->alloc_pool(efi_bs_data,sizeof(text),&exit_data);
	if(status!=EFI_SUCCESS)return status;
	memcpy(exit_data,text,sizeof(text));
	return system->boot_services->exit(image,EFI_ABORTED,sizeof(text),exit_data);
}
