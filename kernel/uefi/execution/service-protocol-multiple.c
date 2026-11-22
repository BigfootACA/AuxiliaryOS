/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"loadfile2-source.h"

static efi_status emit_handle(uintn_t handle,void*context){
	efi_protocol_handle_output*output=context;
	return mm_copy_to_user(output->mm,output->address,&handle,sizeof(handle))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

efi_status efi_service_protocol_install(efi_execution*image,const uint64_t*args,const efi_guid*guid){
	mm_struct*mm=image->domain->mm;
	uintn_t handle;
	if(args[2]!=efi_native_interface||!efi_service_protocol_output(mm,args[0],sizeof(handle)))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(mm,&handle,args[0],sizeof(handle)))return EFI_INVALID_PARAMETER;
	efi_protocol_binding pair={.guid=*guid,.interface=args[3]};
	efi_protocol_handle_output output={.mm=mm,.address=args[0]};
	return efi_protocol_install_many(image->domain,&handle,&pair,1,true,false,emit_handle,&output);
}

#if defined(HAVE_cpu_context_aarch64)
static bool argument(mm_struct*mm,const cpu_context_aarch64*cpu,size_t index,uintn_t*value){
	if(index<8){
		*value=cpu->gregs[index];
		return true;
	}
	size_t offset=(index-8)*sizeof(*value);
	return cpu->sp<=UINTN_MAX-offset&&!mm_copy_from_user(mm,value,cpu->sp+offset,sizeof(*value));
}
#endif

efi_status efi_service_protocol_pairs(efi_execution*image,cpu_context*context,efi_protocol_binding**output,size_t*number){
#if defined(HAVE_cpu_context_aarch64)
	mm_struct*mm=image->domain->mm;
	cpu_context_aarch64*cpu=&context->arm64;
	efi_protocol_binding*pairs=NULL;
	size_t count=0,capacity=0,index=1;
	efi_status status=EFI_INVALID_PARAMETER;
	for(;;){
		uintn_t guid_address,interface;
		if(!argument(mm,cpu,index++,&guid_address))break;
		if(!guid_address){
			*output=pairs;
			*number=count;
			return EFI_SUCCESS;
		}
		if(count==EFI_PROTOCOL_LIMIT||!argument(mm,cpu,index++,&interface))break;
		if(count==capacity){
			size_t next=MIN(capacity?capacity*2:8,(size_t)EFI_PROTOCOL_LIMIT);
			efi_protocol_binding*grown=realloc(pairs,next*sizeof(*pairs));
			if(!grown){
				status=EFI_OUT_OF_RESOURCES;
				break;
			}
			pairs=grown;
			capacity=next;
		}
		if(mm_copy_from_user(mm,&pairs[count].guid,guid_address,sizeof(efi_guid)))break;
		pairs[count++].interface=interface;
	}
	free(pairs);
	return status;
#else
	(void)image;
	(void)context;
	(void)output;
	(void)number;
	return EFI_UNSUPPORTED;
#endif
}

efi_status efi_service_protocol_multiple(efi_execution*image,efi_service_id service,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	mm_struct*mm=image->domain->mm;
	cpu_context_aarch64*cpu=&context->arm64;
	efi_protocol_binding*pairs=NULL;
	size_t count=0;
	uintn_t handle=cpu->x0;
	efi_status status=EFI_INVALID_PARAMETER;
	bool install=service==EFI_SVC_INSTALL_MULTIPLE_PROTOCOL_INTERFACES;
	if(install&&(!efi_service_protocol_output(mm,cpu->x0,sizeof(handle))||mm_copy_from_user(mm,&handle,cpu->x0,sizeof(handle))))goto done;
	status=efi_service_protocol_pairs(image,context,&pairs,&count);
	if(status!=EFI_SUCCESS)goto done;
	if(install){
		efi_protocol_handle_output output={.mm=mm,.address=cpu->x0};
		status = efi_protocol_install_many_excluding(image->domain, &handle, pairs, count,
			true, true, efi_initrd_excluded_handle(image->domain, image->owner),
			emit_handle, &output);
	}else{
		status=efi_protocol_uninstall_many(image->domain,handle,pairs,count);
		if(status!=EFI_SUCCESS&&status!=EFI_ABORTED&&status!=EFI_OUT_OF_RESOURCES)status=EFI_INVALID_PARAMETER;
	}
done:
	free(pairs);
	return status;
#else
	(void)image;
	(void)service;
	(void)context;
	return EFI_UNSUPPORTED;
#endif
}
