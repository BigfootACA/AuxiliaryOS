/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "uefi-initrd"
#include"uefi_loader.h"
#include<efi/protocols/load_file.h>

static const efi_guid load_file2_guid=EFI_LOAD_FILE2_PROTOCOL_GUID;
static const struct{
	vendor_device_path vendor;
	efi_device_path_protocol end;
}initrd_path={
	.vendor={
		.header={MEDIA_DEVICE_PATH,MEDIA_VENDOR_DP,sizeof(vendor_device_path)},
		.guid=LINUX_EFI_INITRD_MEDIA_GUID,
	},
	.end={END_DEVICE_PATH_TYPE,END_ENTIRE_DEVICE_PATH_SUBTYPE,sizeof(efi_device_path_protocol)},
};

efi_status uefi_loader_read_initrd(efi_system_table*st,uefi_initrd*initrd){
	efi_load_file2_protocol*loader=NULL;
	efi_device_path_protocol*path=(efi_device_path_protocol*)&initrd_path;
	efi_handle handle=NULL;
	efi_address memory={.ptr=NULL};
	efi_status status;
	uintn_t size=0,actual,pages;
	if(!st||!st->boot_services||!initrd)return efi_invalid_parameter;
	memzero(initrd,sizeof(*initrd));
	efi_boot_services*bs=st->boot_services;
	status=bs->locate_device_path(&load_file2_guid,&path,&handle);
	if(status!=EFI_SUCCESS)return status;
	status=bs->handle_proto(handle,&load_file2_guid,(void**)&loader);
	if(status!=EFI_SUCCESS)return efi_load_error;
	if(!loader||!loader->load_file)return efi_load_error;
	status=loader->load_file(loader,path,false,&size,NULL);
	if(status!=efi_buffer_too_small||!size||size>SIZE_MAX-(PAGE_SIZE-1))
		return efi_load_error;
	pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	status=bs->alloc_pages(allocate_any_pages,efi_loader_data,pages,&memory);
	if(status!=EFI_SUCCESS)return status;
	if(!memory.ptr)return efi_out_of_resources;
	memzero(memory.ptr,pages*PAGE_SIZE);
	actual=size;
	status=loader->load_file(loader,path,false,&actual,memory.ptr);
	if(status!=EFI_SUCCESS||!actual||actual>size){
		bs->free_pages(memory,pages);
		return efi_load_error;
	}
	initrd->data=memory.ptr,initrd->size=actual,initrd->pages=pages;
	log_info("loaded initrd from Linux EFI LoadFile2 size=%"FMT_UN,actual);
	return EFI_SUCCESS;
}
