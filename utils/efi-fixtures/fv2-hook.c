/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fv2-contract.h"

static efi_boot_services*boot;
static efi_fv2_fixture_control control;
static efi_fv_read_section original;
static const efi_guid fv_guid=EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID;
static const efi_guid hook_guid=EFI_FV2_HOOK_PROTOCOL_GUID;
static const efi_guid path_guid=EFI_DEVICE_PATH_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;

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

static efi_status efiapi read_section(
	const efi_firmware_volume2_protocol*this,const efi_guid*name,uint8_t type,uintn_t instance,
	void**buffer,uintn_t*size,uint32_t*authentication
){
	control.calls++;
	control.allocation=NULL;
	control.mutation_status=EFI_SUCCESS;
	if(control.mode==FV2_FIXTURE_INVALID_BUFFER||control.mode==FV2_FIXTURE_OBJECT_BUFFER){
		*authentication=EFI_AUTH_STATUS_IMAGE_SIGNED;
		*buffer=control.mode==FV2_FIXTURE_INVALID_BUFFER?(void*)1:(void*)this;
		*size=32;
		return EFI_SUCCESS;
	}
	efi_status status=original(this,name,type,instance,buffer,size,authentication);
	if(status!=EFI_SUCCESS)return status;
	*authentication=EFI_AUTH_STATUS_IMAGE_SIGNED;
	control.allocation=*buffer;
	switch(control.mode){
		case FV2_FIXTURE_ZERO_SIZE:*size=0;break;
		case FV2_FIXTURE_OVERSIZE:*size=UINTN_MAX;break;
		case FV2_FIXTURE_REMOVE:
			control.mutation_status=boot->uninstall_proto_interface(control.volume_handle,&fv_guid,control.volume);
			break;
		case FV2_FIXTURE_REPLACE:
			control.replacement=*control.volume;
			control.mutation_status=boot->reinstall_proto_interface(control.volume_handle,&fv_guid,control.volume,&control.replacement);
			break;
		case FV2_FIXTURE_PATH_CHANGE:((memmap_device_path*)control.path)->starting.uintn++;break;
		case FV2_FIXTURE_UNLOAD:control.mutation_status=boot->unload_image(control.driver);break;
		case FV2_FIXTURE_AUTH_FAILED:*authentication=EFI_AUTH_STATUS_TEST_FAILED;break;
		case FV2_FIXTURE_AUTH_NONE:*authentication=0;break;
		case FV2_FIXTURE_AUTH_SIGNED_NOT_TESTED:
			*authentication=EFI_AUTH_STATUS_IMAGE_SIGNED|EFI_AUTH_STATUS_NOT_TESTED;
			break;
		case FV2_FIXTURE_FORWARD:
			*authentication=EFI_AUTH_STATUS_IMAGE_SIGNED;
			break;
		case FV2_FIXTURE_FAULT:__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");break;
		default:break;
	}
	return EFI_SUCCESS;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=control.driver)return EFI_INVALID_PARAMETER;
	efi_status status=boot->uninstall_proto_interface(image,&hook_guid,&control);
	if(status!=EFI_SUCCESS)return status;
	if(control.volume->read_section==read_section)control.volume->read_section=original;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_INVALID_PARAMETER;
	boot=system->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=boot->locate_handle_buffer(search_by_protocol,&fv_guid,NULL,&count,&handles);
	if(status!=EFI_SUCCESS)return status;
	for(uintn_t i=0;i<count;i++){
		efi_firmware_volume2_protocol*volume=NULL;
		if(boot->handle_proto(handles[i],&fv_guid,(void**)&volume)==EFI_SUCCESS&&volume&&!volume->parent){
			control.volume=volume;
			control.volume_handle=handles[i];
			break;
		}
	}
	(void)boot->free_pool(handles);
	if(!control.volume)return EFI_NOT_FOUND;
	status=boot->handle_proto(control.volume_handle,&path_guid,(void**)&control.path);
	if(status!=EFI_SUCCESS)return status;
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(image,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS)return status;
	original=control.volume->read_section;
	control.driver=image;
	status=boot->install_proto_interface(&image,&hook_guid,efi_native_interface,&control);
	if(status!=EFI_SUCCESS)return status;
	control.volume->read_section=read_section;
	loaded->unload=unload;
	return EFI_SUCCESS;
}
