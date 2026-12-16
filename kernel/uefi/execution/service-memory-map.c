/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"retained-binding.h"

#define EFI_MAP_DESCRIPTOR_SIZE 48U

typedef struct user_map_output{
	mm_struct*mm;
	uintn_t address;
	size_t capacity;
	size_t count;
	efi_memory_descriptor pending;
	bool has_pending;
}user_map_output;

static bool user_map_extends(const efi_memory_descriptor*left,const efi_memory_descriptor*right){
	uint64_t bytes;
	if(!left->pages||left->pages>UINT64_MAX/PAGE_SIZE)return false;
	bytes=left->pages*PAGE_SIZE;
	return left->type==right->type&&left->attribute==right->attribute&&
		left->physical_start.uintn<=UINT64_MAX-bytes&&
		left->physical_start.uintn+bytes==right->physical_start.uintn;
}

static int user_map_flush(user_map_output*output){
	if(!output->has_pending)return 0;
	if(output->address&&output->count<output->capacity){
		uint8_t bytes[EFI_MAP_DESCRIPTOR_SIZE]={0};
		memcpy(bytes,&output->pending,sizeof(output->pending));
		if(mm_copy_to_user(output->mm,output->address+output->count*EFI_MAP_DESCRIPTOR_SIZE,bytes,sizeof(bytes)))return EFAULT;
	}
	output->count++;
	output->has_pending=false;
	return 0;
}

static int user_emit(const efi_memory_descriptor*descriptor,size_t index,void*data){
	(void)index;
	user_map_output*output=data;
	efi_memory_descriptor visible=*descriptor;
	efi_memory_descriptor_loader_view(&visible);
	if(output->has_pending&&user_map_extends(&output->pending,&visible)){
		output->pending.pages+=visible.pages;
		return 0;
	}
	if(user_map_flush(output))return EFAULT;
	output->pending=visible;
	output->has_pending=true;
	return 0;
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
	if(status!=EFI_SUCCESS){
		log_warn("EFI GetMemoryMap retained preparation failed: status %#llx",(unsigned long long)status);
		return status;
	}
#endif
	status=efi_configuration_refresh_memory_attributes(image->domain);
	if(status!=EFI_SUCCESS){
		log_warn("EFI GetMemoryMap MAT refresh failed: status %#llx",(unsigned long long)status);
		return status;
	}
	user_map_output output={.mm=mm,.address=args[1],.capacity=size/stride};
	status=efi_domain_walk_memory_map(image->domain,user_emit,&output,&count,&key);
	if(status!=EFI_SUCCESS){
		log_warn("EFI GetMemoryMap snapshot failed: status %#llx",(unsigned long long)status);
		return status;
	}
	if(user_map_flush(&output))return EFI_INVALID_PARAMETER;
	count=output.count;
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
