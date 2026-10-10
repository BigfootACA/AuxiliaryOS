/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"source-private.h"

static efi_status update_path(efi_image_source_operation*operation){
	if(operation->kind!=EFI_IMAGE_SOURCE_LOAD_FILE)return EFI_SUCCESS;
	uintn_t address=0;
	efi_status status=efi_protocol_lookup(operation->domain,operation->source.handle,&gEfiDevicePathProtocolGuid,&address);
	if(status!=EFI_SUCCESS)return EFI_MEDIA_CHANGED;
	void*prefix=NULL;
	size_t size=0;
	status=efi_protocol_read_path(operation->domain,address,&prefix,&size);
	if(status!=EFI_SUCCESS)return status;
	bool multiple=false;
	size_t validated=0;
	if(efi_path_validate(prefix,size,&validated,&multiple)||multiple){
		free(prefix);
		return EFI_INVALID_PARAMETER;
	}
	size_t offset=size-sizeof(efi_device_path_protocol),suffix=operation->path_size-operation->matched;
	if(offset>EFI_PATH_MAX_BYTES-suffix){
		free(prefix);
		return EFI_OUT_OF_RESOURCES;
	}
	uint8_t*path=malloc(offset+suffix);
	if(!path){
		free(prefix);
		return EFI_OUT_OF_RESOURCES;
	}
	memcpy(path,prefix,offset);
	memcpy(path+offset,(uint8_t*)operation->path+operation->matched,suffix);
	free(prefix);
	free(operation->path);
	operation->path=path;
	operation->path_size=offset+suffix;
	operation->matched=offset;
	return EFI_SUCCESS;
}

void efi_image_source_loadfile(efi_execution*image,task*owner,cpu_context*context,efi_image_source_operation*operation,efi_status status){
	uintn_t size=0;
	uintn_t parameter=operation->parameters+offsetof(efi_image_source_parameters,size);
	if(mm_copy_from_user(operation->domain->mm,&size,parameter,sizeof(size)))status=EFI_INVALID_PARAMETER;
	if(status==EFI_BUFFER_TOO_SMALL){
		if(!size||size>EFI_IMAGE_SOURCE_LIMIT||++operation->attempts>EFI_IMAGE_SOURCE_RETRIES){
			efi_image_source_finish(image,context,operation,size>EFI_IMAGE_SOURCE_LIMIT?EFI_OUT_OF_RESOURCES:EFI_BAD_BUFFER_SIZE);
			return;
		}
		status=efi_image_source_region(operation,&operation->buffer,size);
		if(status!=EFI_SUCCESS){
			efi_image_source_finish(image,context,operation,status);
			return;
		}
		operation->size=size;
		operation->phase=EFI_SOURCE_READ_LOAD_FILE;
		uintn_t function=0;
		if(mm_copy_from_user(operation->domain->mm,&function,operation->source.interface,sizeof(function)))status=EFI_INVALID_PARAMETER;
		else{
			uintn_t args[]={operation->source.interface,operation->argument_path+operation->matched,operation->boot_policy,parameter,
				mm_pinned_phys(operation->buffer->memory)};
			status=efi_image_source_call(image,owner,context,operation,function,args,ARRAY_SIZE(args));
		}
		if(status==EFI_SUCCESS)return;
	}else if(!(status&MAX_BIT)){
		if(operation->phase!=EFI_SOURCE_READ_LOAD_FILE||!size||size>operation->size)status=EFI_LOAD_ERROR;
		else{
			operation->size=size;
			status=update_path(operation);
			if(status==EFI_SUCCESS){
				efi_image_source_finish(image,context,operation,EFI_SUCCESS);
				return;
			}
		}
	}
	efi_image_source_fallback(image,owner,context,operation,status);
}
