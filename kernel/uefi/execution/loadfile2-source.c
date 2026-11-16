/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"loadfile2-source.h"
#include"../providers/provider-private.h"
#include<kernel/fs/filesystem.h>

#define EFI_INITRD_CHUNK (64U*1024U)
#define EFI_INITRD_MAX (1024U*1024U*1024U)

static efi_initrd_source*find_source(efi_domain*domain,task*owner){
	for(list*entry=list_first(domain->initrd_sources);entry;entry=list_next(entry)){
		container_val(source,entry,efi_initrd_source,node);
		if(source->owner==owner)return source;
	}
	return NULL;
}

int efi_initrd_prepare(efi_initrd_source*source,file*input){
	int result=file_get_size(input,&source->size);
	if(result)return result;
	if(!source->size||source->size>EFI_INITRD_MAX)return EFBIG;
	source->count=(source->size+EFI_INITRD_CHUNK-1)/EFI_INITRD_CHUNK;
	source->chunks=zalloc(source->count*sizeof(*source->chunks));
	if(!source->chunks)return ENOMEM;
	for(size_t index=0;index<source->count;index++){
		size_t offset=index*EFI_INITRD_CHUNK;
		size_t length=MIN((size_t)EFI_INITRD_CHUNK,source->size-offset);
		if(!(source->chunks[index]=malloc(length)))return ENOMEM;
		if((result=file_pread(input,(off_t)offset,source->chunks[index],length)))return result;
	}
	return 0;
}

void efi_initrd_attach(efi_domain*domain,efi_initrd_source*source,task*owner){
	source->owner=owner;
	mutex_lock_uninterruptible(&domain->lock);
	list_obj_add(&domain->initrd_sources,&source->node);
	source->attached=true;
	mutex_unlock(&domain->lock);
}

void efi_initrd_release(efi_domain*domain,efi_initrd_source*source){
	if(source->attached){
		mutex_lock_uninterruptible(&domain->lock);
		list_obj_strip(&domain->initrd_sources,&source->node);
		mutex_unlock(&domain->lock);
	}
	for(size_t index=0;source->chunks&&index<source->count;index++)free(source->chunks[index]);
	free(source->chunks);
}

uintn_t efi_initrd_excluded_handle(efi_domain*domain,task*owner){
	mutex_lock_uninterruptible(&domain->lock);
	uintn_t handle=find_source(domain,owner)?0:domain->initrd_handle;
	mutex_unlock(&domain->lock);
	return handle;
}

efi_status efi_initrd_read(efi_domain*domain,task*owner,uintn_t size_address,uintn_t buffer){
	uintn_t capacity;
	if(!efi_provider_user_range(domain->mm,size_address,sizeof(capacity),VM_READ|VM_WRITE)||
		mm_copy_from_user(domain->mm,&capacity,size_address,sizeof(capacity)))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_initrd_source*source=find_source(domain,owner);
	efi_status status=EFI_NOT_FOUND;
	if(!source)goto done;
	uintn_t required=source->size;
	if(mm_copy_to_user(domain->mm,size_address,&required,sizeof(required))){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(capacity<required||!buffer){status=EFI_BUFFER_TOO_SMALL;goto done;}
	if(!efi_provider_user_range(domain->mm,buffer,required,VM_WRITE)){status=EFI_INVALID_PARAMETER;goto done;}
	for(size_t index=0;index<source->count;index++){
		size_t offset=index*EFI_INITRD_CHUNK;
		size_t length=MIN((size_t)EFI_INITRD_CHUNK,source->size-offset);
		if(buffer>UINTN_MAX-offset||mm_copy_to_user(domain->mm,buffer+offset,source->chunks[index],length)){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=EFI_SUCCESS;
done:
	mutex_unlock(&domain->lock);
	return status;
}
