/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"

static efi_controller_operation*operation_new(efi_execution*image,uintn_t controller,const efi_guest_call_ops*completion,void*data){
	efi_controller_operation*operation=zalloc(sizeof(*operation));
	if(!operation)return NULL;
	operation->domain=image->domain;
	operation->actor=(uintn_t)image;
	operation->status=EFI_SUCCESS;
	operation->completion=completion;
	operation->completion_data=data;
	if(!efi_protocol_handle_valid(image->domain,controller))operation->status=EFI_INVALID_PARAMETER;
	else operation->status=efi_controller_claim_job(operation,controller);
	operation->parameter_pages=1;
	if(operation->status==EFI_SUCCESS)
		operation->status=efi_domain_allocate_owned(
			image->domain,efi_bs_data,operation->parameter_pages,VM_READ|VM_WRITE,&operation->parameters
		);
	return operation;
}

static void begin(efi_execution*image,task*owner,cpu_context*context,efi_controller_operation*operation){
	if(operation->status==EFI_SUCCESS){
		efi_controller_advance(image,owner,context,operation);
		return;
	}
	const efi_guest_call_ops*completion=operation->completion;
	void*data=operation->completion_data;
	efi_status status=operation->status;
	operation->completion=NULL;
	efi_controller_operation_free(operation);
	completion->complete(image,owner,context,data,status);
}

void efi_controller_connect(
	efi_execution*image,task*owner,cpu_context*context,uintn_t controller,bool recursive,
	const efi_guest_call_ops*completion,void*data
){
	efi_controller_operation*operation=operation_new(image,controller,completion,data);
	if(!operation){
		completion->complete(image,owner,context,data,EFI_OUT_OF_RESOURCES);
		return;
	}
	operation->request=EFI_CONTROLLER_CONNECT;
	operation->recursive=recursive;
	operation->jobs[0]=(efi_controller_job){.controller=controller,.root=true};
	operation->job_count=1;
	begin(image,owner,context,operation);
}

void efi_controller_disconnect(
	efi_execution*image,task*owner,cpu_context*context,uintn_t controller,uintn_t driver,uintn_t child,
	const efi_guest_call_ops*completion,void*data
){
	efi_controller_operation*operation=operation_new(image,controller,completion,data);
	if(!operation){
		completion->complete(image,owner,context,data,EFI_OUT_OF_RESOURCES);
		return;
	}
	operation->request=EFI_CONTROLLER_DISCONNECT;
	if(operation->status==EFI_SUCCESS)operation->status=efi_controller_disconnect_jobs(operation,controller,driver,child);
	begin(image,owner,context,operation);
}
