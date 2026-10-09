/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"../providers/provider-private.h"

#define EFI_IMAGE_SOURCE_LIMIT (64U*1024U*1024U)

typedef struct efi_image_source{
	void*data;
	size_t size;
}efi_image_source;

static int read_source(void*context,uint64_t offset,void*buffer,size_t size){
	efi_image_source*source=context;
	if(offset>source->size||size>source->size-offset)return ENOEXEC;
	memcpy(buffer,(uint8_t*)source->data+offset,size);
	return 0;
}

efi_status efi_service_image_load(efi_execution*image,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_image_record*parent,*record=NULL;
	void*path=NULL;
	size_t path_size=0;
	size_t matched=0;
	uintn_t device=0;
	efi_image_source source={0};
	pe_image pe={0};
	efi_status status=EFI_INVALID_PARAMETER;
	if(!efi_service_protocol_output(domain->mm,args[5],sizeof(uintn_t)))return status;
	if(!(parent=efi_image_find_get(domain,args[1])))return status;
	if(args[2]){
		status=efi_protocol_read_path(domain,args[2],&path,&path_size);
		if(status!=EFI_SUCCESS)goto done;
		(void)efi_provider_image_source(domain,path,path_size,false,NULL,NULL,&device,&matched);
	}
	if(args[3]){
		status=EFI_INVALID_PARAMETER;
		if(!args[4])goto done;
		if(args[4]>EFI_IMAGE_SOURCE_LIMIT){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		source.size=args[4];
		if(!(source.data=malloc(source.size))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		if(mm_copy_from_user(domain->mm,source.data,args[3],source.size)){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}else{
		if(!path){
			status=EFI_NOT_FOUND;
			goto done;
		}
		status=efi_provider_image_source(domain,path,path_size,true,&source.data,&source.size,&device,&matched);
		if(status!=EFI_SUCCESS)goto done;
	}
	pe_reader reader={.read=read_source,.context=&source,.size=source.size};
	int r=pe_image_parse(&reader,&pe);
	if(!r)r=efi_image_materialize(domain,&reader,&pe,args[1],&record);
	if(!r){
		efi_loaded_image_protocol*loaded=(void*)mm_phys_to_virt(record->metadata);
		loaded->device_handle=(efi_handle)device;
	}
	if(!r)r=efi_image_publish(record,path,path_size,NULL,0);
	if(!r&&matched){
		efi_loaded_image_protocol*loaded=(void*)mm_phys_to_virt(record->metadata);
		loaded->file_path=(void*)(record->details+matched);
	}
	if(r){
		status=r==ENOMEM?EFI_OUT_OF_RESOURCES:r==ENOTSUP?EFI_UNSUPPORTED:EFI_LOAD_ERROR;
		goto done;
	}
	uintn_t handle=record->metadata;
	status=mm_copy_to_user(domain->mm,args[5],&handle,sizeof(handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
done:
	if(status!=EFI_SUCCESS)efi_image_detach(record);
	efi_image_unref(record);
	efi_image_unref(parent);
	pe_image_close(&pe);
	free(source.data);
	free(path);
	return status;
}
