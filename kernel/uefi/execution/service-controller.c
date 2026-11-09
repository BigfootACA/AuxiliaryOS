/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

void efi_controller_operation_free(efi_controller_operation*operation){
	if(!operation)return;
	efi_controller_candidates_clear(operation);
	if(operation->remaining)efi_domain_free_owned(operation->domain,operation->remaining,operation->remaining_pages);
	if(operation->parameters)
		efi_domain_free_owned(operation->domain,operation->parameters,operation->parameter_pages);
	while(operation->transaction_count)efi_controller_transaction_release(operation->domain,&operation->transactions[--operation->transaction_count]);
	if(operation->completion&&operation->completion->release)operation->completion->release(operation->completion_data);
	free(operation);
}

efi_status efi_controller_claim_job(efi_controller_operation*operation,uintn_t controller){
	for(size_t i=0;i<operation->transaction_count;i++)if(operation->transactions[i].controller==controller)return EFI_SUCCESS;
	if(operation->transaction_count>=ARRAY_SIZE(operation->transactions))return EFI_OUT_OF_RESOURCES;
	efi_controller_transaction*transaction=&operation->transactions[operation->transaction_count];
	efi_status status=efi_controller_transaction_acquire(operation->domain,transaction,operation->actor,controller);
	if(status==EFI_SUCCESS)operation->transaction_count++;
	return status;
}

void efi_controller_advance(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation){
	bool pending;
	if(operation->request==EFI_CONTROLLER_CONNECT)pending=efi_controller_connect_advance(image,owner,context,operation);
	else pending=efi_controller_disconnect_advance(image,owner,context,operation);
	if(pending)return;
	efi_status status=operation->status;
	if(operation->request==EFI_CONTROLLER_EXCLUSIVE){
		if(status==EFI_SUCCESS)status=efi_service_protocol_open(image,EFI_SVC_OPEN_PROTOCOL,operation->open_args);
		else if(status!=EFI_OUT_OF_RESOURCES)status=EFI_ACCESS_DENIED;
	}
#if defined(HAVE_cpu_context_aarch64)
	if(!operation->completion)context->arm64.x0=status;
#else
	(void)context;
#endif
	const efi_guest_call_ops*completion=operation->completion;
	void*data=operation->completion_data;
	operation->completion=NULL;
	efi_controller_operation_free(operation);
	if(completion)completion->complete(image,owner,context,data,status);
}

static void controller_return(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	efi_controller_operation*operation=data;
	operation->last=status;
	efi_controller_advance(image,owner,context,operation);
}

static void controller_release(void*data){
	efi_controller_operation_free(data);
}

const efi_guest_call_ops efi_controller_call_ops={
	.complete=controller_return,
	.release=controller_release,
};

#if defined(HAVE_cpu_context_aarch64)
static efi_status copy_context(efi_controller_operation*operation,uintn_t address){
	if(!address)return EFI_SUCCESS;
	for(size_t i=0;i<ARRAY_SIZE(operation->context_handles);i++){
		uintn_t handle;
		if(address>UINTN_MAX-i*sizeof(handle))return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(operation->domain->mm,&handle,address+i*sizeof(handle),sizeof(handle)))return EFI_INVALID_PARAMETER;
		if(!handle)return EFI_SUCCESS;
		if(!efi_protocol_handle_valid(operation->domain,handle))return EFI_INVALID_PARAMETER;
		operation->context_handles[operation->context_count++]=handle;
	}
	return EFI_INVALID_PARAMETER;
}

static efi_status copy_remaining(efi_controller_operation*operation,uintn_t address){
	if(!address)return EFI_SUCCESS;
	void*path=NULL;
	size_t size=0;
	efi_status status=efi_protocol_read_path(operation->domain,address,&path,&size);
	if(status!=EFI_SUCCESS)return status;
	efi_device_path_protocol first;
	memcpy(&first,path,sizeof(first));
	operation->end_path=first.type==DEVICE_PATH_TYPE_END&&first.sub_type==DEVICE_PATH_SUB_TYPE_END;
	operation->remaining_pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	status=efi_domain_allocate_owned(operation->domain,efi_bs_data,operation->remaining_pages,VM_READ|VM_WRITE,&operation->remaining);
	if(status==EFI_SUCCESS)memcpy((void*)mm_phys_to_virt(operation->remaining),path,size);
	free(path);
	return status;
}

static efi_status prepare_exclusive(efi_controller_operation*operation,const uint64_t*args){
	if(mm_copy_from_user(operation->domain->mm,&operation->open_guid,args[1],sizeof(efi_guid)))return EFI_INVALID_PARAMETER;
	memcpy(operation->open_args,args,sizeof(operation->open_args));
	memcpy((void*)mm_phys_to_virt(operation->parameters),&operation->open_guid,sizeof(efi_guid));
	operation->open_args[1]=operation->parameters;
	size_t count=0;
	efi_status status=efi_protocol_exclusive_drivers(
		operation->domain,args[0],&operation->open_guid,operation->drivers,ARRAY_SIZE(operation->drivers),&count
	);
	if(status!=EFI_SUCCESS)return status;
	/* BY_DRIVER opens are unique for a protocol; stop that agent's controller tree. */
	if(!count){
		operation->job_count=operation->job_index=0;
		return EFI_SUCCESS;
	}
	return efi_controller_disconnect_jobs(operation,args[0],operation->drivers[0],0);
}
#endif

bool efi_controller_service(efi_execution*image,task*owner,efi_service_id service,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	efi_status status;
	if(service==EFI_SVC_OPEN_PROTOCOL){
		status=efi_service_protocol_open(image,service,cpu->gregs);
		if(status!=EFI_ACCESS_DENIED||!(cpu->x5&EFI_OPEN_PROTOCOL_EXCLUSIVE)){
			cpu->x0=status;
			return true;
		}
	}
	if(image->tpl>TPL_CALLBACK){
		cpu->x0=EFI_UNSUPPORTED;
		return true;
	}
	if(!efi_protocol_handle_valid(image->domain,cpu->x0)){
		cpu->x0=EFI_INVALID_PARAMETER;
		return true;
	}
	efi_controller_operation*operation=zalloc(sizeof(*operation));
	if(!operation){
		cpu->x0=EFI_OUT_OF_RESOURCES;
		return true;
	}
	operation->domain=image->domain;
	operation->actor=(uintn_t)image;
	operation->status=EFI_SUCCESS;
	status=efi_controller_claim_job(operation,cpu->x0);
	if(status!=EFI_SUCCESS)goto fail;
	operation->parameter_pages=1;
	status=efi_domain_allocate_owned(
		image->domain,efi_bs_data,operation->parameter_pages,VM_READ|VM_WRITE,&operation->parameters
	);
	if(status!=EFI_SUCCESS)goto fail;
	if(service==EFI_SVC_CONNECT_CONTROLLER){
		operation->request=EFI_CONTROLLER_CONNECT;
		operation->recursive=!!cpu->x3;
		operation->jobs[0]=(efi_controller_job){.controller=cpu->x0,.root=true};
		operation->job_count=1;
		if((status=copy_context(operation,cpu->x1))!=EFI_SUCCESS)goto fail;
		if((status=copy_remaining(operation,cpu->x2))!=EFI_SUCCESS)goto fail;
	}else if(service==EFI_SVC_DISCONNECT_CONTROLLER){
		operation->request=EFI_CONTROLLER_DISCONNECT;
		if((cpu->x1&&!efi_protocol_handle_valid(image->domain,cpu->x1))||(cpu->x2&&!efi_protocol_handle_valid(image->domain,cpu->x2))){
			status=EFI_INVALID_PARAMETER;
			goto fail;
		}
		status=efi_controller_disconnect_jobs(operation,cpu->x0,cpu->x1,cpu->x2);
		if(status!=EFI_SUCCESS)goto fail;
	}else{
		operation->request=EFI_CONTROLLER_EXCLUSIVE;
		if((status=prepare_exclusive(operation,cpu->gregs))!=EFI_SUCCESS)goto fail;
	}
	efi_controller_advance(image,owner,context,operation);
	return true;
fail:
	efi_controller_operation_free(operation);
	cpu->x0=status;
	return true;
#else
	(void)image;
	(void)owner;
	(void)service;
	(void)context;
	return false;
#endif
}
