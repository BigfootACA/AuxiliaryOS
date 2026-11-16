/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/load_file.h>

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t index=0;index<size;index++)out[index]=in[index];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t index=0;index<size;index++)out[index]=(uint8_t)value;
	return destination;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	(void)image;
	if(!system||!system->boot_services)return EFI_LOAD_ERROR;
	const efi_guid protocol=EFI_LOAD_FILE2_PROTOCOL_GUID;
	efi_load_file2_protocol*loader=NULL;
	efi_status status=system->boot_services->locate_proto(&protocol,NULL,(void**)&loader);
	if(status==EFI_NOT_FOUND)return EFI_SUCCESS;
	if(status!=EFI_SUCCESS||!loader||!loader->load_file)return EFI_COMPROMISED_DATA;
	efi_device_path_protocol end={DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(end)};
	uint8_t buffer[32];
	memset(buffer,0xa5,sizeof(buffer));
	uintn_t size=sizeof(buffer);
	status=loader->load_file(loader,&end,false,&size,buffer);
	if(status!=EFI_NOT_FOUND)return EFI_COMPROMISED_DATA;
	for(size_t index=0;index<sizeof(buffer);index++)if(buffer[index]!=0xa5)return EFI_COMPROMISED_DATA;
	return EFI_SUCCESS;
}
