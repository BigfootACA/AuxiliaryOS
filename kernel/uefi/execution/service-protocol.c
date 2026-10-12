/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"

typedef struct notification_output{
	mm_struct*mm;
	const uint64_t*args;
	efi_service_id service;
	uintn_t buffer;
}notification_output;

static bool output_pointer(mm_struct*mm,uintn_t address){
	uintn_t value;
	return address&&!mm_copy_from_user(mm,&value,address,sizeof(value))&&!mm_copy_to_user(mm,address,&value,sizeof(value));
}

bool efi_guest_memory_range(mm_struct*mm,uintn_t address,size_t size,uint32_t permissions){
	if(!size)return true;
	exec_memory_access access={.operation=EXEC_MEMORY_PROBE,.address=address,.size=size,.permissions=permissions};
	int delegated=exec_task_memory_access(task_current(),mm,&access);
	if(delegated!=ENOSYS)return delegated==0;
	if(!mm||!address||address<VIRT_USER_START||size>VIRT_USER_END||address>VIRT_USER_END-size)return false;
	uintn_t end=address+size;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->end<=address)continue;
		if(area->start>address||(area->prot&permissions)!=permissions)break;
		address=MIN(end,area->end);
		if(address==end)break;
	}
	spinlock_unlock(&mm->lock);
	return address==end;
}

bool efi_service_protocol_output(mm_struct*mm,uintn_t address,size_t size){
	return address&&efi_guest_memory_range(mm,address,size,VM_WRITE);
}

static efi_status emit_notification(uintn_t handle,uintn_t interface,void*context){
	notification_output*output=context;
	const uint64_t*args=output->args;
	mm_struct*mm=output->mm;
	if(output->service==EFI_SVC_LOCATE_PROTOCOL)return mm_copy_to_user(mm,args[2],&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	if(output->service==EFI_SVC_LOCATE_HANDLE){
		uintn_t capacity,size=sizeof(handle);
		if(mm_copy_from_user(mm,&capacity,args[3],sizeof(capacity))||mm_copy_to_user(mm,args[3],&size,sizeof(size)))
			return EFI_INVALID_PARAMETER;
		if(capacity<size)return EFI_BUFFER_TOO_SMALL;
		if(!args[4]||mm_copy_to_user(mm,args[4],&handle,sizeof(handle)))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	uintn_t number=1;
	if(mm_copy_to_user(mm,output->buffer,&handle,sizeof(handle))||mm_copy_to_user(mm,args[3],&number,sizeof(number))||
		mm_copy_to_user(mm,args[4],&output->buffer,sizeof(output->buffer)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status locate_notification(efi_execution*image,efi_service_id service,const uint64_t*args,const efi_guid*guid){
	uintn_t registration=service==EFI_SVC_LOCATE_PROTOCOL?args[1]:args[2];
	notification_output output={.mm=image->domain->mm,.args=args,.service=service};
	efi_status status;
	if(!registration)return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_LOCATE_PROTOCOL&&!output_pointer(output.mm,args[2]))return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_LOCATE_HANDLE&&!output_pointer(output.mm,args[3]))return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_LOCATE_HANDLE_BUFFER){
		if(!output_pointer(output.mm,args[3])||!output_pointer(output.mm,args[4]))return EFI_INVALID_PARAMETER;
		status=efi_domain_allocate_pool(image->domain,efi_bs_data,sizeof(uintn_t),&output.buffer);
		if(status!=EFI_SUCCESS)return status;
	}
	status=efi_protocol_notify_read(image->domain,registration,guid,emit_notification,&output);
	if(status!=EFI_SUCCESS&&output.buffer)efi_domain_free_pool(image->domain,output.buffer);
	return status;
}

static efi_status locate_handles(
	efi_domain*domain,efi_service_id service,const uint64_t*args,const uintn_t*handles,size_t count
){
	if(service==EFI_SVC_LOCATE_HANDLE){
		uintn_t capacity=0,size=count*sizeof(uintn_t);
		if(mm_copy_from_user(domain->mm,&capacity,args[3],sizeof(capacity)))return EFI_INVALID_PARAMETER;
		if(mm_copy_to_user(domain->mm,args[3],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		if(!count)return EFI_NOT_FOUND;
		if(capacity<size)return EFI_BUFFER_TOO_SMALL;
		if(mm_copy_to_user(domain->mm,args[4],handles,size))return EFI_INVALID_PARAMETER;
		return EFI_SUCCESS;
	}
	if(!count)return EFI_NOT_FOUND;
	uintn_t buffer=0,number=count;
	if(efi_domain_allocate_pool(domain,efi_bs_data,count*sizeof(uintn_t),&buffer)!=EFI_SUCCESS)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_to_user(domain->mm,buffer,handles,count*sizeof(uintn_t))||
		mm_copy_to_user(domain->mm,args[3],&number,sizeof(number))||mm_copy_to_user(domain->mm,args[4],&buffer,sizeof(buffer))){
		efi_domain_free_pool(domain,buffer);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static efi_status locate(efi_execution*image,efi_service_id service,const uint64_t*args){
	efi_domain*domain=image->domain;
	efi_guid guid;
	bool all=service!=EFI_SVC_LOCATE_PROTOCOL&&args[0]==search_all_handles;
	if(service==EFI_SVC_LOCATE_PROTOCOL){
		uintn_t interface=0;
		if(mm_copy_from_user(domain->mm,&guid,args[0],sizeof(guid)))return EFI_INVALID_PARAMETER;
		if(args[1])return locate_notification(image,service,args,&guid);
		efi_status status=efi_protocol_first(domain,&guid,&interface);
		if(status!=EFI_SUCCESS)return status;
		return mm_copy_to_user(domain->mm,args[2],&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(args[0]==search_by_register_notify)return locate_notification(image,service,args,NULL);
	if(args[0]!=search_all_handles&&args[0]!=search_by_protocol)return EFI_UNSUPPORTED;
	if(!all&&mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	/* Concurrent installations may grow the registry, so reserve the complete bounded snapshot. */
	uintn_t*handles=malloc(EFI_PROTOCOL_LIMIT*sizeof(*handles));
	if(!handles)return EFI_OUT_OF_RESOURCES;
	size_t count=efi_protocol_handles(domain,all?NULL:&guid,handles,EFI_PROTOCOL_LIMIT);
	efi_status status=locate_handles(domain,service,args,handles,count);
	free(handles);
	return status;
}

efi_status efi_service_protocol(efi_execution*image,efi_service_id service,const uint64_t*args){
	if(!image||!image->domain||!args)return EFI_INVALID_PARAMETER;
	efi_domain*domain=image->domain;
	efi_guid guid;
	uintn_t handle=args[0],interface=0;
	switch(service){
		case EFI_SVC_LOCATE_HANDLE:
		case EFI_SVC_LOCATE_HANDLE_BUFFER:
		case EFI_SVC_LOCATE_PROTOCOL:return locate(image,service,args);
		case EFI_SVC_OPEN_PROTOCOL:case EFI_SVC_CLOSE_PROTOCOL:
		case EFI_SVC_OPEN_PROTOCOL_INFORMATION:case EFI_SVC_PROTOCOLS_PER_HANDLE:
			return efi_service_protocol_open(image,service,args);
		case EFI_SVC_LOCATE_DEVICE_PATH:return efi_service_protocol_path(image,args);
		default:break;
	}
	if(service==EFI_SVC_REGISTER_PROTOCOL_NOTIFY){
		uintn_t registration=0;
		if(!args[0]||!output_pointer(domain->mm,args[2])||mm_copy_from_user(domain->mm,&guid,args[0],sizeof(guid)))
			return EFI_INVALID_PARAMETER;
		efi_status status=efi_protocol_register_notify(domain,&guid,args[1],&registration);
		if(status!=EFI_SUCCESS)return status;
		if(mm_copy_to_user(domain->mm,args[2],&registration,sizeof(registration))){
			efi_protocol_unregister_notify(domain,registration);
			return EFI_INVALID_PARAMETER;
		}
		return EFI_SUCCESS;
	}
	if(mm_copy_from_user(domain->mm,&guid,args[1],sizeof(guid)))return EFI_INVALID_PARAMETER;
	if(service==EFI_SVC_INSTALL_PROTOCOL_INTERFACE){
		return efi_service_protocol_install(image,args,&guid);
	}
	if(service==EFI_SVC_REINSTALL_PROTOCOL_INTERFACE)return efi_protocol_modify(domain,handle,&guid,args[2],args[3],false);
	if(service==EFI_SVC_UNINSTALL_PROTOCOL_INTERFACE)return efi_protocol_modify(domain,handle,&guid,args[2],0,true);
	efi_status status=efi_protocol_lookup(domain,handle,&guid,&interface);
	if(status!=EFI_SUCCESS)return status;
	return mm_copy_to_user(domain->mm,args[2],&interface,sizeof(interface))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}
