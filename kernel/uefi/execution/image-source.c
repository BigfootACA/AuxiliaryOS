/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

typedef struct efi_image_source{
	const void*data;
	size_t size;
}efi_image_source;

static int read_source(void*context,uint64_t offset,void*buffer,size_t size){
	efi_image_source*source=context;
	if(offset>source->size||size>source->size-offset)return ENOEXEC;
	memcpy(buffer,(const uint8_t*)source->data+offset,size);
	return 0;
}

efi_status efi_image_load_bytes(
	efi_domain*domain,uintn_t parent,const void*path,size_t path_size,const void*bytes,size_t size,
	uintn_t device,size_t matched,uintn_t output
){
	efi_image_record*record=NULL;
	efi_image_source source={bytes,size};
	pe_image pe={0};
	efi_status status=EFI_INVALID_PARAMETER;
	if(!bytes||!size||!efi_service_protocol_output(domain->mm,output,sizeof(uintn_t)))return status;
	pe_reader reader={.read=read_source,.context=&source,.size=source.size};
	int r=pe_image_parse(&reader,&pe);
	if(!r)r=efi_image_materialize(domain,&reader,&pe,parent,&record);
	if(!r){
		record->device=device;
		record->path_prefix=matched;
	}
	if(!r)r=efi_image_publish(record,path,path_size,NULL,0);
	if(r){
		status=r==ENOMEM?EFI_OUT_OF_RESOURCES:r==ENOTSUP?EFI_UNSUPPORTED:EFI_LOAD_ERROR;
		goto done;
	}
	uintn_t handle=record->metadata;
	status=mm_copy_to_user(domain->mm,output,&handle,sizeof(handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
done:
	if(status!=EFI_SUCCESS)efi_image_detach(record);
	efi_image_unref(record);
	pe_image_close(&pe);
	return status;
}
