/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-decoder-contract.h"
#include<efi/protocols/loaded_image.h>

static efi_boot_services*boot;
static image_decoder_contract*contract;
static efi_hii_image_decoder_protocol protocol;
static bool removed;
static const efi_guid decoder_guid=EFI_HII_IMAGE_DECODER_PROTOCOL_GUID;
static const efi_guid jpeg_guid=EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID;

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

static bool valid(const efi_hii_image_decoder_protocol*this,const void*bytes,uintn_t size){
	if(this!=&protocol||!bytes||size!=522)return false;
	const uint8_t*data=bytes;
	if(data[0]!=0xff||data[1]!=0xd8)return false;
	if(boot->unload_image(contract->driver)!=EFI_ACCESS_DENIED)contract->failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,32,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)contract->failed=true;
	return true;
}

static efi_status efiapi names(const efi_hii_image_decoder_protocol*this,efi_guid**out,uint16_t*count){
	if(this!=&protocol||!out||!count)return EFI_INVALID_PARAMETER;
	contract->names++;
	*out=(efi_guid*)&jpeg_guid;
	*count=1;
	return EFI_SUCCESS;
}

static efi_status efiapi info(const efi_hii_image_decoder_protocol*this,const void*bytes,uintn_t size,efi_image_decoder_info**out){
	if(!out||!valid(this,bytes,size))return EFI_INVALID_PARAMETER;
	contract->infos++;
	efi_image_decoder_jpeg_info*result=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,sizeof(*result),(void**)&result);
	if(status!=EFI_SUCCESS)return status;
	memset(result,0,sizeof(*result));
	result->header=(efi_image_decoder_info){.decoder=jpeg_guid,.size=sizeof(*result),.width=2,.height=2,.color=EFI_IMAGE_DECODER_RGB,.depth=24};
	result->scan=EFI_IMAGE_JPEG_PROGRESSIVE;
	*out=&result->header;
	return EFI_SUCCESS;
}

static efi_status efiapi decode(const efi_hii_image_decoder_protocol*this,const void*bytes,uintn_t size,efi_image_output**out,bool transparent){
	if(!out||transparent||!valid(this,bytes,size))return EFI_INVALID_PARAMETER;
	contract->decodes++;
	if(contract->mode==DECODER_FIXTURE_FAULT)*(volatile uint64_t*)0=1;
	if(contract->mode==DECODER_FIXTURE_FAIL)return EFI_DEVICE_ERROR;
	if(contract->mode==DECODER_FIXTURE_BAD_OUTPUT){
		*out=(void*)1;
		return EFI_SUCCESS;
	}
	efi_image_output*result=NULL;
	efi_status status=boot->alloc_pool(efi_bs_data,sizeof(*result)+4*sizeof(efi_graphics_output_blt_pixel),(void**)&result);
	if(status!=EFI_SUCCESS)return status;
	memset(result,0,sizeof(*result));
	result->width=result->height=2;
	result->image.bitmap=(void*)(result+1);
	for(unsigned i=0;i<4;i++)result->image.bitmap[i]=(efi_graphics_output_blt_pixel){83,201,17,0};
	*out=result;
	if(contract->mode==DECODER_FIXTURE_REMOVE){
		status=boot->uninstall_proto_interface(contract->handle,&decoder_guid,&protocol);
		if(status!=EFI_SUCCESS)contract->failed=true;
		else removed=true;
	}
	return EFI_SUCCESS;
}

static efi_status efiapi unload(efi_handle image){
	if(image!=contract->driver)return EFI_INVALID_PARAMETER;
	if(!removed){
		efi_status status=boot->uninstall_proto_interface(contract->handle,&decoder_guid,&protocol);
		if(status!=EFI_SUCCESS)return status;
	}
	contract->unloads++;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!image)return EFI_LOAD_ERROR;
	boot=system->boot_services;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->load_options_size!=sizeof(*contract))return EFI_LOAD_ERROR;
	contract=loaded->load_options;
	contract->driver=image;
	loaded->unload=unload;
	protocol=(efi_hii_image_decoder_protocol){names,info,decode};
	return boot->install_proto_interface(&contract->handle,&decoder_guid,efi_native_interface,&protocol);
}
