/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"call-private.h"
#include"discovery.h"
#include"device-path/device-path-private.h"
#include"../execution/execution-private.h"

struct efi_provider_call{
	efi_domain*domain;
	efi_provider_instance*instance;
	efi_execution*image;
	task*owner;
	cpu_context*context;
	const efi_provider_continuation_ops*ops;
	void*data;
	bool pending;
	bool background;
};

efi_status efi_provider_invoke(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args){
	if(!domain||!args||type>=EFI_PROVIDER_COUNT||method>UINT_MAX)return EFI_UNSUPPORTED;
	efi_provider_instance*instance=efi_provider_call_get(domain,(efi_provider_type)type,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
	efi_status status=instance->ops->invoke(domain,instance->state,(unsigned)method,args);
	efi_provider_call_put(domain,instance);
	return status;
}

efi_status efi_provider_invoke_result(efi_domain*domain,uint64_t type,uint64_t method,
	const uint64_t*args,uintn_t*result){
	if(result)*result=0;
	if(!domain||!args||!result||type>=EFI_PROVIDER_COUNT||method>UINT_MAX)return EFI_UNSUPPORTED;
	efi_provider_instance*instance=efi_provider_call_get(domain,(efi_provider_type)type,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
	efi_status status=instance->ops->invoke_result?
		instance->ops->invoke_result(domain,instance->state,(unsigned)method,args,result):
		EFI_UNSUPPORTED;
	efi_provider_call_put(domain,instance);
	return status;
}

static efi_status capture(efi_domain*domain,efi_provider_instance*instance,unsigned method,const uint64_t*registers,uintn_t stack,uint64_t*args){
	unsigned count=0;
	if(instance->ops->argument_count)count=instance->ops->argument_count(method);
	if(count==EFI_PROVIDER_NO_ARGUMENTS){
		memzero(args,EFI_PROVIDER_ARGUMENTS_MAX*sizeof(*args));
		return EFI_SUCCESS;
	}
	if(!count||count>EFI_PROVIDER_ARGUMENTS_MAX)return EFI_UNSUPPORTED;
	return efi_provider_capture_arguments(domain->mm,count,registers,stack,args);
}

efi_status efi_provider_invoke_guest(
	efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*registers,uintn_t stack
){
	if(!domain||!registers||type>=EFI_PROVIDER_COUNT||method>UINT_MAX)return EFI_UNSUPPORTED;
	if(domain->vm_boot_disk&&(type==EFI_PROVIDER_BLOCK||type==EFI_PROVIDER_FILESYSTEM))return EFI_UNSUPPORTED;
	efi_provider_instance*instance=efi_provider_call_get(domain,(efi_provider_type)type,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
	uint64_t args[EFI_PROVIDER_ARGUMENTS_MAX];
	efi_status status=capture(domain,instance,(unsigned)method,registers,stack,args);
	if(status==EFI_SUCCESS)status=instance->ops->invoke(domain,instance->state,(unsigned)method,args);
	efi_provider_call_put(domain,instance);
	return status;
}

efi_status efi_provider_call_bind(efi_provider_call*call,const efi_provider_continuation_ops*ops,void*data){
	if(!call||call->ops||!ops||!ops->resume||!ops->release)return EFI_INVALID_PARAMETER;
	call->ops=ops;
	call->data=data;
	return EFI_SUCCESS;
}

bool efi_provider_call_pending(const efi_provider_call*call){
	return call&&call->pending;
}

task*efi_provider_call_owner(efi_provider_call*call){
	return call?call->owner:NULL;
}

efi_tpl efi_provider_call_tpl(const efi_provider_call*call){
	return call&&call->image?call->image->tpl:TPL_APPLICATION;
}

efi_image_record*efi_provider_call_image_get(efi_provider_call*call,uintn_t function){
	if(!call)return NULL;
	efi_image_record*record=efi_image_code_owner_get(call->domain,function);
	if(!record)record=efi_image_ref(call->image->current);
	return record;
}

efi_status efi_provider_call_unbind(efi_provider_call*call){
	if(!call||call->pending)return EFI_ACCESS_DENIED;
	const efi_provider_continuation_ops*ops=call->ops;
	void*data=call->data;
	call->ops=NULL;
	call->data=NULL;
	if(ops)ops->release(call->domain,call->instance->state,data);
	return EFI_SUCCESS;
}

/* Enter and leave with the call mutex held; the guest always runs without it. */
static void finish(efi_provider_call*call){
	efi_domain*domain=call->domain;
	efi_provider_instance*instance=call->instance;
	bool background=call->background;
	if(call->ops)call->ops->release(domain,instance->state,call->data);
	free(call);
	efi_provider_call_drop(domain,instance,background);
}

static void unwind(void*data){
	efi_provider_call*call=data;
	if(!call->instance->ops->concurrent_calls)
		mutex_lock_uninterruptible(&call->instance->call_lock);
	finish(call);
}

static void resume(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	efi_provider_call*call=data;
	call->image=image;
	call->owner=owner;
	call->context=context;
	call->pending=false;
	if(!call->instance->ops->concurrent_calls)
		mutex_lock_uninterruptible(&call->instance->call_lock);
	if(!efi_event_live(call->domain))status=EFI_ABORTED;
	else status=call->ops->resume(call,call->instance->state,call->data,status);
	if(call->pending){
		if(!call->instance->ops->concurrent_calls)mutex_unlock(&call->instance->call_lock);
		return;
	}
#if defined(HAVE_cpu_context_aarch64)
	context->arm64.x0=status;
#endif
	finish(call);
}

static const efi_guest_call_ops guest_ops={.complete=resume,.release=unwind};

efi_status efi_provider_call_upcall(
	efi_provider_call*call,efi_image_record*record,uintn_t function,const uintn_t*args,unsigned count
){
	if(!call||!call->ops||call->pending||!record)return EFI_INVALID_PARAMETER;
	efi_status status=efi_guest_upcall_begin_arguments(
		call->image,call->owner,call->context,record,function,args,count,&guest_ops,call
	);
	if(status==EFI_SUCCESS)call->pending=true;
	return status;
}

bool efi_provider_service(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	efi_domain*domain=image->domain;
	uint64_t type=cpu->x9,method=cpu->x10;
	uintn_t result=0;
	bool has_result=type==EFI_PROVIDER_DEVICE_PATH_UTILITIES;
	efi_status status=EFI_UNSUPPORTED;
	if(type>=EFI_PROVIDER_COUNT||method>UINT_MAX)goto done;
	efi_provider_instance*instance=efi_provider_call_get(domain,(efi_provider_type)type,EFI_PROVIDER_CALL_CONTEXT);
	if(!instance){
		status=efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
		goto done;
	}
	if(instance->ops->invoke_result&&instance->ops->returns_value&&
		instance->ops->returns_value((unsigned)method))has_result=true;
	uint64_t args[EFI_PROVIDER_ARGUMENTS_MAX];
	status=capture(domain,instance,(unsigned)method,cpu->gregs,cpu->sp,args);
	bool contextual=instance->ops->begin!=NULL;
	if(status==EFI_SUCCESS&&contextual&&instance->ops->needs_context)contextual=instance->ops->needs_context((unsigned)method,args);
	if(status!=EFI_SUCCESS||!contextual){
		if(status==EFI_SUCCESS){
			if(type==EFI_PROVIDER_DEVICE_PATH_UTILITIES){
				status=efi_device_path_call(domain,(unsigned)method,args,&result);
			}else if(has_result){
				status=instance->ops->invoke_result(domain,instance->state,(unsigned)method,args,&result);
			}else if(instance->ops->invoke)status=instance->ops->invoke(domain,instance->state,(unsigned)method,args);
			else status=EFI_UNSUPPORTED;
		}
		efi_provider_call_put(domain,instance);
		goto done;
	}
	efi_provider_call*call=zalloc(sizeof(*call));
	if(!call){
		efi_provider_call_put(domain,instance);
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	call->domain=domain;
	call->instance=instance;
	call->image=image;
	call->owner=owner;
	call->context=context;
	call->background=efi_provider_discovery_current(domain);
	status=instance->ops->begin(call,domain,instance->state,(unsigned)method,args);
	if(call->pending){
		if(!instance->ops->concurrent_calls)mutex_unlock(&instance->call_lock);
		return true;
	}
	finish(call);
done:
	cpu->x0=has_result?(status==EFI_SUCCESS?result:0):status;
#else
	(void)image;
	(void)owner;
	(void)context;
#endif
	return true;
}
