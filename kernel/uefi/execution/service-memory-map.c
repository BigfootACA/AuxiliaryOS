/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"retained-binding.h"

#define EFI_MAP_DESCRIPTOR_SIZE 48U

typedef struct user_map_output{
	mm_struct*mm;
	uintn_t address;
	size_t capacity;
}user_map_output;

static int user_emit(const efi_memory_descriptor*descriptor,size_t index,void*data){
	user_map_output*output=data;
	uint8_t bytes[EFI_MAP_DESCRIPTOR_SIZE]={0};
	if(!output->address||index>=output->capacity)return 0;
	efi_memory_descriptor visible=*descriptor;
	efi_memory_descriptor_loader_view(&visible);
	memcpy(bytes,&visible,sizeof(visible));
	return mm_copy_to_user(output->mm,output->address+index*EFI_MAP_DESCRIPTOR_SIZE,bytes,sizeof(bytes));
}

efi_status efi_service_memory_map(efi_execution*image,const uint64_t*args){
	mm_struct*mm=image->domain->mm;
	uintn_t size=0,key=0,stride=EFI_MAP_DESCRIPTOR_SIZE;
	uint32_t version=1;
	size_t count=0;
	efi_status status;
	if(mm_copy_from_user(mm,&size,args[0],sizeof(size)))return EFI_INVALID_PARAMETER;
	if(size>UINTN_MAX-args[1])return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(mm,args[3],&stride,sizeof(stride))||mm_copy_to_user(mm,args[4],&version,sizeof(version)))return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(mm,args[0],&size,sizeof(size))||mm_copy_to_user(mm,args[2],&key,sizeof(key)))return EFI_INVALID_PARAMETER;
#if defined(HAVE_cpu_context_aarch64)
	status=efi_execution_retained_prepare(image->domain);
	if(status!=EFI_SUCCESS)return status;
#endif
	status=efi_configuration_refresh_memory_attributes(image->domain);
	if(status!=EFI_SUCCESS)return status;
	user_map_output output={.mm=mm,.address=args[1],.capacity=size/stride};
	status=efi_domain_walk_memory_map(image->domain,user_emit,&output,&count,&key);
	if(status!=EFI_SUCCESS)return status;
	if(count>UINTN_MAX/stride)return EFI_OUT_OF_RESOURCES;
	uintn_t required=count*stride;
	if(mm_copy_to_user(mm,args[0],&required,sizeof(required)))return EFI_INVALID_PARAMETER;
	if(!args[1])return required?EFI_BUFFER_TOO_SMALL:EFI_INVALID_PARAMETER;
	if(size<required)return EFI_BUFFER_TOO_SMALL;
	if(mm_copy_to_user(mm,args[2],&key,sizeof(key)))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&image->domain->lock);
	image->domain->last_memory_map_key=key;
	mutex_unlock(&image->domain->lock);
	return EFI_SUCCESS;
}
