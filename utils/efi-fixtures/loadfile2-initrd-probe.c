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
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	const efi_guid protocol_guid=EFI_LOAD_FILE2_PROTOCOL_GUID;
	struct{
		vendor_device_path vendor;
		efi_device_path_protocol end;
	}path={
		.vendor={
			.header={MEDIA_DEVICE_PATH,MEDIA_VENDOR_DP,sizeof(vendor_device_path)},
			.guid=LINUX_EFI_INITRD_MEDIA_GUID,
		},
		.end={END_DEVICE_PATH_TYPE,END_ENTIRE_DEVICE_PATH_SUBTYPE,sizeof(efi_device_path_protocol)},
	};
	efi_device_path_protocol*remaining=(void*)&path;
	efi_handle handle=NULL;
	efi_boot_services*boot=system->boot_services;
#ifdef EFI_INITRD_EXPECT_ABSENT
	if (boot->locate_device_path(&protocol_guid, &remaining, &handle) != EFI_NOT_FOUND)
		return EFI_COMPROMISED_DATA;
	const efi_guid path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_load_file2_protocol replacement = {0};
	efi_handle replacement_handle = NULL;

	if (boot->install_multiple_proto_interfaces(&replacement_handle, &path_guid, &path,
		&protocol_guid, &replacement, NULL) != EFI_SUCCESS || !replacement_handle)
		return EFI_COMPROMISED_DATA;
	remaining = (void *)&path;
	if (boot->locate_device_path(&protocol_guid, &remaining, &handle) != EFI_SUCCESS ||
		handle != replacement_handle ||
		boot->uninstall_multiple_proto_interfaces(replacement_handle, &path_guid, &path,
			&protocol_guid, &replacement, NULL) != EFI_SUCCESS)
		return EFI_COMPROMISED_DATA;
	return EFI_SUCCESS;
#else
	efi_load_file2_protocol*loader=NULL;
	if(boot->locate_device_path(&protocol_guid,&remaining,&handle)!=EFI_SUCCESS||!handle||
		boot->handle_proto(handle,&protocol_guid,(void**)&loader)!=EFI_SUCCESS||
		!loader||!loader->load_file)return EFI_NOT_FOUND;
	const efi_guid path_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
	efi_load_file2_protocol duplicate = {0};
	efi_handle duplicate_handle = NULL;

	if (boot->install_multiple_proto_interfaces(&duplicate_handle, &path_guid, &path,
		&protocol_guid, &duplicate, NULL) != EFI_ALREADY_STARTED || duplicate_handle)
		return EFI_COMPROMISED_DATA;
	if(remaining->type!=END_DEVICE_PATH_TYPE||remaining->sub_type!=END_ENTIRE_DEVICE_PATH_SUBTYPE)
		return EFI_COMPROMISED_DATA;
#ifdef EFI_INITRD_ALTERNATE
	const uint8_t expected[]="efi-initrd-peer";
#else
	const uint8_t expected[]="efi-initrd-test";
#endif
	uint8_t buffer[sizeof(expected)+2];
	memset(buffer,0xa5,sizeof(buffer));
	uintn_t size=0;
	if(loader->load_file(loader,NULL,false,&size,NULL)!=EFI_INVALID_PARAMETER||
		loader->load_file(loader,remaining,false,NULL,NULL)!=EFI_INVALID_PARAMETER||
		loader->load_file(NULL,remaining,false,&size,NULL)!=EFI_INVALID_PARAMETER)
		return EFI_COMPROMISED_DATA;
	if(loader->load_file(loader,remaining,false,&size,NULL)!=EFI_BUFFER_TOO_SMALL||
		size!=sizeof(expected)-1)return EFI_COMPROMISED_DATA;
	if(loader->load_file(loader,remaining,true,&size,NULL)!=EFI_UNSUPPORTED)
		return EFI_COMPROMISED_DATA;
	size=1;
	if(loader->load_file(loader,remaining,false,&size,buffer+1)!=EFI_BUFFER_TOO_SMALL||
		size!=sizeof(expected)-1||buffer[1]!=0xa5)return EFI_COMPROMISED_DATA;
	if(loader->load_file(loader,remaining,false,&size,(void*)1)!=EFI_INVALID_PARAMETER)
		return EFI_COMPROMISED_DATA;
	if(loader->load_file(loader,remaining,false,&size,buffer+1)!=EFI_SUCCESS||
		size!=sizeof(expected)-1||buffer[0]!=0xa5||buffer[size+1]!=0xa5)
		return EFI_COMPROMISED_DATA;
	for(size_t index=0;index<size;index++)if(buffer[index+1]!=expected[index])
		return EFI_COMPROMISED_DATA;
	return system->con_stdout->output_string(system->con_stdout,L"EFI initrd LoadFile2 probe passed\r\n");
#endif
}
