/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<platform.h>
#include"../providers/call-private.h"

efi_status efi_guest_upcall_begin_arguments(
	efi_execution*image,task*owner,cpu_context*context,efi_image_record*record,
	uintn_t function,const uintn_t*args,unsigned count,const efi_guest_call_ops*ops,void*data
){
#if defined(HAVE_cpu_context_aarch64)
	if(!image||!image->domain||!owner||!context||!record||record->domain!=image->domain)
		return EFI_INVALID_PARAMETER;
	if(!ops||!ops->complete||!args||count>EFI_GUEST_ARGUMENTS_MAX)return EFI_INVALID_PARAMETER;
	if(image->call_depth>=EFI_IMAGE_CALL_DEPTH)return EFI_OUT_OF_RESOURCES;
	if(!efi_guest_address_valid(image->domain->mm,function))return EFI_INVALID_PARAMETER;
	bool internal_service=(function==efi_stub_address(image->domain,EFI_SVC_STALL)&&count==1)||
		(function==efi_stub_address(image->domain,EFI_SVC_START_IMAGE)&&count==3);
	uintn_t stubs=image->domain->stubs;
	uintn_t stubs_end=stubs+(uintn_t)EFI_SVC_COUNT*EFI_STUB_SIZE;
	if(function>=stubs&&function<stubs_end&&!internal_service)
		return EFI_INVALID_PARAMETER;
	efi_image_record*code_owner=efi_image_code_owner_get(image->domain,function);
	efi_provider_instance*code_provider=NULL;
	bool code_provider_background=false;
	efi_provider_type provider_type;
	unsigned provider_method;
	if(!code_owner&&!internal_service){
		code_provider=efi_provider_stub_call_get(
			image->domain,function,&provider_type,&provider_method,&code_provider_background
		);
		/* AllocatePages/AllocatePool may return an executable thunk which is
		 * intentionally outside every image record.  The guest executable
		 * mapping was validated above; keep the target record pinned and do not
		 * require a provider owner for this ordinary callback. */
	}
	if(!efi_image_callback_pin(record)){
		efi_image_unref(code_owner);
		efi_provider_stub_call_put(image->domain,code_provider,code_provider_background);
		return EFI_ACCESS_DENIED;
	}
	efi_image_record*code_pin=code_owner&&code_owner!=record?efi_image_callback_pin(code_owner):NULL;
	bool code_unavailable=code_owner&&code_owner!=record&&!code_pin;
	efi_image_unref(code_owner);
	if(code_unavailable){
		efi_image_call_put(record);
		efi_provider_stub_call_put(image->domain,code_provider,code_provider_background);
		return EFI_ACCESS_DENIED;
	}
	uintn_t stack=0;
	efi_status status=efi_domain_allocate_owned(image->domain,efi_bs_data,EFI_IMAGE_STACK_PAGES,VM_READ|VM_WRITE,&stack);
	if(status!=EFI_SUCCESS){
		efi_image_call_put(code_pin);
		efi_provider_stub_call_put(image->domain,code_provider,code_provider_background);
		efi_image_call_put(record);
		return status;
	}
	efi_image_call*call=&image->calls[image->call_depth++];
	efi_guest_save(image,owner,context,&call->guest);
	call->type=EFI_IMAGE_CALL_GUEST;
	call->target=record;
	call->code_target=code_pin;
	call->code_provider=code_provider;
	call->code_provider_background=code_provider_background;
	call->callback_depth=image->callback_depth;
	call->stack=stack;
	call->ops=ops;
	call->data=data;
	image->current=record;
	cpu_context_aarch64*cpu=&context->arm64;
	memzero(cpu->gregs,sizeof(cpu->gregs));
	memzero(cpu->vregs,sizeof(cpu->vregs));
	cpu->fpsr=cpu->fpcr=0;
	unsigned registers=MIN(count,EFI_GUEST_REGISTER_ARGUMENTS);
	for(unsigned i=0;i<registers;i++)cpu->gregs[i]=args[i];
	size_t stack_bytes=(count-registers)*sizeof(*args);
	cpu->sp=stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE-round_up(stack_bytes,EFI_GUEST_STACK_ALIGNMENT);
	if(stack_bytes)memcpy((void*)mm_phys_to_virt(cpu->sp),args+registers,stack_bytes);
	cpu->elr=function;
	cpu->lr=efi_stub_address(image->domain,EFI_SVC_IMAGE_CALL_RETURN);
	owner->user_tls=0;
	arm_write_tpidr(0);
	return EFI_SUCCESS;
#else
	(void)image;
	(void)owner;
	(void)context;
	(void)record;
	(void)function;
	(void)args;
	(void)count;
	(void)ops;
	(void)data;
	return EFI_UNSUPPORTED;
#endif
}

efi_status efi_guest_upcall_begin(
	efi_execution*image,task*owner,cpu_context*context,efi_image_record*record,
	uintn_t function,const uintn_t*args,const efi_guest_call_ops*ops,void*data
){
	return efi_guest_upcall_begin_arguments(image,owner,context,record,function,args,4,ops,data);
}
