/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"service-trace.h"
#if defined(HAVE_cpu_context_aarch64)
#include"retained-binding.h"
#endif

static bool output_pointer(mm_struct*mm,uintn_t address,uintn_t*old){
	return !mm_copy_from_user(mm,old,address,sizeof(*old))&&!mm_copy_to_user(mm,address,old,sizeof(*old));
}

#if defined(HAVE_cpu_context_aarch64)
static efi_status prepare_retained_allocation(efi_execution*image,efi_service_id service,uintn_t address,size_t pages){
	mutex_lock_uninterruptible(&image->domain->lock);
	bool failed=image->domain->retained_prepare_failed;
	mutex_unlock(&image->domain->lock);
	if(failed)return EFI_SUCCESS;
	efi_status status=efi_execution_retained_prepare(image->domain);
	if(status==EFI_SUCCESS)return status;
	log_warn("EFI allocation could not prepare retained Runtime: status %#llx",(unsigned long long)status);
	mutex_lock_uninterruptible(&image->domain->lock);
	if(!image->domain->retained_prepare_failed){
		image->domain->retained_prepare_failed=true;
		image->domain->retained_prepare_status=status;
	}
	mutex_unlock(&image->domain->lock);
	(void)service;
	(void)address;
	(void)pages;
	return EFI_SUCCESS;
}
#endif

efi_status efi_service_memory(
	efi_execution*image,efi_service_id service,const uint64_t*args,
	efi_service_trace_call*trace
){
	efi_status status;
	uintn_t address=0,output;
	mm_struct*mm=image->domain->mm;
	if(service==EFI_SVC_ALLOCATE_PAGES||service==EFI_SVC_ALLOCATE_POOL){
		output=service==EFI_SVC_ALLOCATE_PAGES?args[3]:args[2];
		if(!output_pointer(mm,output,&address))return EFI_INVALID_PARAMETER;
		if(service==EFI_SVC_ALLOCATE_PAGES){
			if(args[0]>=allocate_max||args[1]>UINT32_MAX)return EFI_INVALID_PARAMETER;
			/* Capture the validated input before allocation replaces it.
			 * AllocateAnyPages has no input address. */
			if(trace->sequence&&(args[0]==allocate_max_address||args[0]==allocate_address)){
				trace->allocation_address=address;
				trace->has_allocation_address=true;
			}
			status=efi_domain_allocate_pages(image->domain,args[0],args[1],args[2],&address);
		}else{
			if(args[0]>UINT32_MAX)return EFI_INVALID_PARAMETER;
			status=efi_domain_allocate_pool(image->domain,args[0],args[1],&address);
		}
		if(status!=EFI_SUCCESS)return status;
#if defined(HAVE_cpu_context_aarch64)
		status=prepare_retained_allocation(image,service,address,args[2]);
		if(status!=EFI_SUCCESS)return status;
#endif
		if(mm_copy_to_user(mm,output,&address,sizeof(address))){
			if(service==EFI_SVC_ALLOCATE_PAGES)efi_domain_free_pages(image->domain,address,args[2]);
			else efi_domain_free_pool(image->domain,address);
			return EFI_INVALID_PARAMETER;
		}
		return EFI_SUCCESS;
	}
	if(service==EFI_SVC_FREE_PAGES)return efi_domain_free_pages(image->domain,args[0],args[1]);
	if(service==EFI_SVC_FREE_POOL)return efi_domain_free_pool(image->domain,args[0]);
	if(service==EFI_SVC_CALCULATE_CRC32){
		uint8_t buffer[1024];
		uint32_t crc=0;
		if(!efi_guest_memory_range(mm,args[0],args[1],VM_READ))return EFI_INVALID_PARAMETER;
		for(size_t at=0;at<args[1];){
			size_t size=MIN(sizeof(buffer),args[1]-at);
			if(args[0]>UINTN_MAX-at||mm_copy_from_user(mm,buffer,args[0]+at,size))return EFI_INVALID_PARAMETER;
			crc=crc32_update(crc,buffer,size);
			at+=size;
		}
		return mm_copy_to_user(mm,args[2],&crc,sizeof(crc))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(service==EFI_SVC_COPY_MEM||service==EFI_SVC_SET_MEM){
		uint8_t buffer[1024];
		size_t length=service==EFI_SVC_COPY_MEM?args[2]:args[1];
		bool backward=service==EFI_SVC_COPY_MEM&&args[0]>args[1]&&args[0]-args[1]<length;
		if(!efi_guest_memory_range(mm,args[0],length,VM_WRITE))goto bad_memory;
		if(service==EFI_SVC_COPY_MEM&&!efi_guest_memory_range(mm,args[1],length,VM_READ))goto bad_memory;
		for(size_t done=0;done<length;){
			size_t size=MIN(sizeof(buffer),length-done);
			size_t at=backward?length-done-size:done;
			if(service==EFI_SVC_SET_MEM)memset(buffer,args[2],size);
			else if(args[1]>UINTN_MAX-at||mm_copy_from_user(mm,buffer,args[1]+at,size))goto bad_memory;
			if(args[0]>UINTN_MAX-at||mm_copy_to_user(mm,args[0]+at,buffer,size))goto bad_memory;
			done+=size;
		}
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
bad_memory:
	efi_execution_abort(image,0,"invalid pointer in a void memory service");
	task_exit_signal(SIGSEGV);
}
