/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-contract.h"

static const efi_guid control_guid=DXE_CONTROL_GUID;
static const efi_guid token_guid=DXE_TOKEN_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid fv_guid=EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID;
static dxe_fixture_control*fixture;
static volatile uint64_t initialized=UINT64_C(0x9861a5d2046b3c78);
static volatile uint64_t*volatile relocated=&initialized;
static volatile uint64_t zeroed;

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

static efi_status efiapi unload(efi_handle image){
	(void)image;
	if(!fixture)return EFI_DEVICE_ERROR;
	if(fixture->unload_failure)return EFI_ACCESS_DENIED;
	fixture->unloads++;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(*relocated!=UINT64_C(0x9861a5d2046b3c78)||zeroed)return EFI_LOAD_ERROR;
	zeroed=(uintn_t)image;
	efi_boot_services*boot=system->boot_services;
	dxe_fixture_control*control=NULL;
	if(boot->locate_proto(&control_guid,NULL,(void**)&control)!=EFI_SUCCESS||!control)return EFI_NOT_FOUND;
	fixture=control;
	efi_loaded_image_protocol*loaded=NULL,*parent=NULL;
	efi_firmware_volume2_protocol*volume=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||!loaded->parent_handle||
		boot->handle_proto(loaded->parent_handle,&loaded_guid,(void**)&parent)!=EFI_SUCCESS||!parent||
		(parent->image_code_type!=efi_bs_code&&parent->image_code_type!=efi_loader_code)||parent->image_size<4096||
		boot->handle_proto(loaded->device_handle,&fv_guid,(void**)&volume)!=EFI_SUCCESS||!volume){
		control->validation_status=EFI_COMPROMISED_DATA;
		return EFI_COMPROMISED_DATA;
	}
	media_fw_vol_filepath_device_path*file=(void*)loaded->file_path;
	loaded->unload=unload;
	if(!file||file->header.sub_type!=MEDIA_PIWG_FW_FILE_DP||file->header.length!=sizeof(*file)||control->count>=32){
		control->validation_status=EFI_PROTOCOL_ERROR;
		return EFI_PROTOCOL_ERROR;
	}
	unsigned id=file->fv_file_name.data4[7];
	control->images[control->count]=image;
	control->entries[control->count++]=id;
	control->recursive_status=control->services->dispatch();
	if(id==DXE_PROVIDER)return boot->install_proto_interface(&image,&token_guid,efi_native_interface,control);
	if(id==DXE_CONSUMER){
		void*token=NULL;
		return boot->locate_proto(&token_guid,NULL,&token);
	}
	if(id==DXE_CHILD&&!volume->parent)control->validation_status=EFI_COMPROMISED_DATA;
	if(id==DXE_FAILURE)return EFI_DEVICE_ERROR;
	return EFI_SUCCESS;
}
