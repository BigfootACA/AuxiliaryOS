/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-private.h"
#include"../protocols/protocol-private.h"

typedef enum efi_mutation_phase{
	EFI_MUTATION_DISCONNECT,
	EFI_MUTATION_STOP_RETURN,
	EFI_MUTATION_CONNECT_RETURN,
}efi_mutation_phase;

typedef struct efi_protocol_mutation{
	efi_domain*domain;
	efi_controller_transaction transaction;
	efi_service_id service;
	efi_mutation_phase phase;
	uintn_t handle;
	uintn_t replacement;
	efi_protocol_binding*pairs;
	size_t count;
	uintn_t drivers[EFI_PROTOCOL_LIMIT];
	size_t driver_count;
	size_t driver_index;
	efi_status result;
	const efi_guest_call_ops*ops;
}efi_protocol_mutation;

static void mutation_release(void*data){
	efi_protocol_mutation*mutation=data;
	efi_controller_transaction_release(mutation->domain,&mutation->transaction);
	free(mutation->pairs);
	free(mutation);
}

static void mutation_finish(cpu_context*context,efi_protocol_mutation*mutation){
	if(mutation->service==EFI_SVC_UNINSTALL_MULTIPLE_PROTOCOL_INTERFACES&&mutation->result!=EFI_SUCCESS&&
		mutation->result!=EFI_ABORTED&&mutation->result!=EFI_OUT_OF_RESOURCES)mutation->result=EFI_INVALID_PARAMETER;
#if defined(HAVE_cpu_context_aarch64)
	context->arm64.x0=mutation->result;
#else
	(void)context;
#endif
	mutation_release(mutation);
}

static bool already_stopping(efi_execution*image,uintn_t handle,uintn_t agent){
	for(unsigned i=0;i<image->call_depth;i++){
		efi_image_call*call=&image->calls[i];
		if(call->ops!=&efi_controller_call_ops)continue;
		efi_controller_operation*operation=call->data;
		if(operation->request==EFI_CONTROLLER_CONNECT||!operation->job_index||operation->driver_index>=operation->driver_count)continue;
		if(operation->phase!=EFI_CONTROLLER_CHILD_STOP_RETURN&&operation->phase!=EFI_CONTROLLER_STOP_RETURN)continue;
		if(operation->jobs[operation->job_index-1].controller==handle&&operation->drivers[operation->driver_index]==agent)return true;
	}
	return false;
}

static void mutation_restore(efi_execution*image,task*owner,cpu_context*context,efi_protocol_mutation*mutation){
	mutation->phase=EFI_MUTATION_CONNECT_RETURN;
	if(!efi_protocol_handle_valid(image->domain,mutation->handle)){
		mutation_finish(context,mutation);
		return;
	}
	efi_controller_connect(image,owner,context,mutation->handle,true,mutation->ops,mutation);
}

static void mutation_advance(efi_execution*image,task*owner,cpu_context*context,efi_protocol_mutation*mutation){
	if(mutation->driver_index<mutation->driver_count){
		uintn_t agent=mutation->drivers[mutation->driver_index++];
		if(already_stopping(image,mutation->handle,agent)){
			mutation->result=EFI_ACCESS_DENIED;
			mutation_restore(image,owner,context,mutation);
			return;
		}
		mutation->phase=EFI_MUTATION_STOP_RETURN;
		efi_controller_disconnect(image,owner,context,mutation->handle,agent,0,mutation->ops,mutation);
		return;
	}
	if(mutation->service==EFI_SVC_REINSTALL_PROTOCOL_INTERFACE){
		mutation->result=efi_protocol_modify(
			image->domain,mutation->handle,&mutation->pairs[0].guid,mutation->pairs[0].interface,mutation->replacement,false
		);
	}else mutation->result=efi_protocol_uninstall_many(image->domain,mutation->handle,mutation->pairs,mutation->count);
	if(mutation->result==EFI_ACCESS_DENIED||mutation->service==EFI_SVC_REINSTALL_PROTOCOL_INTERFACE){
		mutation_restore(image,owner,context,mutation);
		return;
	}
	mutation_finish(context,mutation);
}

static void mutation_complete(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status) __attribute__((unused));
static void mutation_complete(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	efi_protocol_mutation*mutation=data;
	if(mutation->phase==EFI_MUTATION_CONNECT_RETURN){
		/* Reconnection is best effort; the mutation's original status is retained. */
		mutation_finish(context,mutation);
		return;
	}
	if(status!=EFI_SUCCESS){
		mutation->result=status==EFI_OUT_OF_RESOURCES?status:EFI_ACCESS_DENIED;
		mutation_restore(image,owner,context,mutation);
		return;
	}
	mutation->phase=EFI_MUTATION_DISCONNECT;
	mutation_advance(image,owner,context,mutation);
}

#if defined(HAVE_cpu_context_aarch64)
static const efi_guest_call_ops mutation_ops={
	.complete=mutation_complete,
	.release=mutation_release,
};
#endif

bool efi_service_protocol_mutation(efi_execution*image,task*owner,efi_service_id service,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	efi_protocol_mutation*mutation=zalloc(sizeof(*mutation));
	if(!mutation){
		cpu->x0=EFI_OUT_OF_RESOURCES;
		return true;
	}
	mutation->domain=image->domain;
	mutation->service=service;
	mutation->handle=cpu->x0;
	mutation->replacement=cpu->x3;
	mutation->ops=&mutation_ops;
	efi_status status;
	if(image->tpl>TPL_CALLBACK){
		status=EFI_UNSUPPORTED;
		goto fail;
	}
	if(service==EFI_SVC_UNINSTALL_MULTIPLE_PROTOCOL_INTERFACES){
		status=efi_service_protocol_pairs(image,context,&mutation->pairs,&mutation->count);
		if(status!=EFI_SUCCESS)goto fail;
	}else{
		mutation->count=1;
		if(!(mutation->pairs=zalloc(sizeof(*mutation->pairs)))){
			status=EFI_OUT_OF_RESOURCES;
			goto fail;
		}
		if(mm_copy_from_user(image->domain->mm,&mutation->pairs[0].guid,cpu->x1,sizeof(efi_guid))){
			status=EFI_INVALID_PARAMETER;
			goto fail;
		}
		mutation->pairs[0].interface=cpu->x2;
	}
	status=efi_controller_transaction_acquire(image->domain,&mutation->transaction,(uintn_t)image,mutation->handle);
	if(status!=EFI_SUCCESS)goto fail;
	if(service==EFI_SVC_REINSTALL_PROTOCOL_INTERFACE){
		efi_protocol_entry*prepared=NULL;
		efi_protocol_binding replacement={.guid=mutation->pairs[0].guid,.interface=mutation->replacement};
		status=efi_protocol_entry_new(image->domain,&replacement,&prepared);
		efi_protocol_entry_free(prepared);
		if(status!=EFI_SUCCESS)goto fail;
	}
	status=efi_protocol_mutation_drivers(
		image->domain,mutation->handle,mutation->pairs,mutation->count,mutation->drivers,ARRAY_SIZE(mutation->drivers),&mutation->driver_count
	);
	if(status!=EFI_SUCCESS)goto fail;
	mutation_advance(image,owner,context,mutation);
	return true;
fail:
	if(service==EFI_SVC_UNINSTALL_MULTIPLE_PROTOCOL_INTERFACES&&status!=EFI_ABORTED&&status!=EFI_OUT_OF_RESOURCES)status=EFI_INVALID_PARAMETER;
	mutation_release(mutation);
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
