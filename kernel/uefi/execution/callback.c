/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"virtual.h"
#if defined(HAVE_cpu_context_aarch64)
#include"arm64/cpu-state.h"
#include"boot-exit-private.h"
#endif

void efi_execution_tpl(efi_execution*image,efi_tpl tpl){
	if(image->tpl_registered)efi_event_tpl_change(image->domain,image->tpl,tpl);
	image->tpl=tpl;
}

void efi_execution_callbacks_unwind(efi_execution*image,unsigned depth){
	free(image->continuation.handles);
	memzero(&image->continuation,sizeof(image->continuation));
	while(image->callback_depth>depth){
		efi_callback_frame*frame=&image->callbacks[--image->callback_depth];
		free(frame->guest.continuation.handles);
#if defined(HAVE_cpu_context_aarch64)
		if(frame->interrupt)image->arm64_cpu.registers[ARM64_EMULATED_DAIF]=frame->saved_daif;
#endif
		efi_event_complete(image->domain,frame->notification.event);
		memzero(frame,sizeof(*frame));
	}
}

void efi_execution_callbacks_release(efi_execution*image){
	efi_execution_callbacks_unwind(image,0);
	efi_event_dispatch_idle(image->domain,(uintn_t)image);
}

#if defined(HAVE_cpu_context_aarch64)
static void callback_fault(efi_execution*image,uintn_t pc,const char*reason){
	efi_execution_abort(image,pc,reason);
	task_exit_signal(SIGSEGV);
}
#endif

void efi_execution_prepare_resume(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	if(!owner||!context||context->arch!=ARCH_ARM64)return;
	if(!efi_event_live(image->domain))task_exit_signal(SIGKILL);
	efi_boot_exit_check_layout(image);
	cpu_context_aarch64*cpu=&context->arm64;
	for(;;){
		if(!efi_event_live(image->domain))task_exit_signal(SIGKILL);
		/* An explicit firmware call must complete before returning its status.
		 * Guest IRQ masking only defers unsolicited asynchronous work. */
		bool service=image->service_resume||image->continuation.type!=EFI_EVENT_CONTINUE_NONE;
		bool masked=image->arm64_cpu.exception_depth||(image->arm64_cpu.registers[ARM64_EMULATED_DAIF]&ARM64_EMULATED_IRQ_MASK);
		if(!service&&masked)return;
		if(image->continuation.type!=EFI_EVENT_CONTINUE_NONE){
			efi_status status;
			if(efi_service_event_continue(image,&status))cpu->x0=status;
		}
		efi_event_notification notification;
		if(efi_event_take_enabled(image->domain,(uintn_t)image,&notification,!masked)){
			const efi_notification_call_ops*ops=notification.event->call.ops;
			if(ops&&ops->validate&&!ops->validate(image->domain,notification.event->call.data)){
				efi_event_complete(image->domain,notification.event);
				continue;
			}
			if(ops&&ops->prepare&&!ops->prepare(image->domain,notification.event->call.data,notification.arguments,notification.argument_count)){
				efi_event_complete(image->domain,notification.event);
				continue;
			}
			if(image->callback_depth>=EFI_CALLBACK_DEPTH){
				efi_event_complete(image->domain,notification.event);
				callback_fault(image,cpu->elr,"event callback nesting limit exceeded");
			}
			efi_image_record*pin=notification.image_record;
			if(!efi_guest_address_valid(image->domain->mm,notification.function)){
				efi_event_complete(image->domain,notification.event);
				callback_fault(image,notification.function,"event callback is not executable");
			}
			uintn_t first=0,second=0;
			switch(notification.abi){
				case EFI_NOTIFICATION_EVENT_CONTEXT:
					first=notification.handle;
					second=notification.context;
					break;
				case EFI_NOTIFICATION_SINGLE_ARGUMENT:
					first=notification.argument;
					break;
				case EFI_NOTIFICATION_SCALAR_ARGUMENTS:
					if(notification.argument_count<=EFI_NOTIFICATION_ARGUMENT_MAX)break;
					__attribute__((fallthrough));
				default:
					efi_event_complete(image->domain,notification.event);
					callback_fault(image,notification.function,"event callback ABI is invalid");
			}
			efi_callback_frame*frame=&image->callbacks[image->callback_depth++];
			efi_guest_save(image,owner,context,&frame->guest);
			frame->notification=notification;
			frame->interrupt=!!(notification.event->call.flags&EFI_NOTIFICATION_INTERRUPT);
			frame->saved_daif=image->arm64_cpu.registers[ARM64_EMULATED_DAIF];
			if(frame->interrupt)image->arm64_cpu.registers[ARM64_EMULATED_DAIF]|=ARM64_EMULATED_IRQ_MASK;
			if(pin)image->current=pin;
			efi_execution_tpl(image,notification.tpl);
			cpu->x0=first;
			cpu->x1=second;
			if(notification.abi==EFI_NOTIFICATION_SCALAR_ARGUMENTS)
				for(unsigned i=0;i<EFI_NOTIFICATION_ARGUMENT_MAX;i++)cpu->gregs[i]=notification.arguments[i];
			cpu->elr=notification.function;
			cpu->lr=efi_stub_address(image->domain,EFI_SVC_CALLBACK_RETURN);
			image->service_resume=false;
			return;
		}
		if(image->continuation.type==EFI_EVENT_CONTINUE_NONE){
			if(!image->callback_depth)efi_event_dispatch_idle(image->domain,(uintn_t)image);
			image->service_resume=false;
			return;
		}
		/* A foreign thread may temporarily mask a queued CHECK notification. */
		task_msleep(1);
	}
#else
	(void)binding;
	(void)owner;
	(void)context;
#endif
}

void efi_execution_resume(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
#endif
#if defined(__aarch64__)
	if(efi_execution_el1(image->domain->execution)){
		efi_el1_run(image,owner,context);
		return;
	}
#endif
	efi_execution_prepare_resume(binding,owner,context);
#if defined(HAVE_cpu_context_aarch64)
	/* Continuations may restore another logical level. Select its execution
	 * root after all frame changes, immediately before returning to EL0. */
	if(!owner||!context||context->arch!=ARCH_ARM64)return;
	int error=efi_arm64_cpu_resume_image(image);
	if(error==ECANCELED)task_exit_signal(SIGKILL);
	if(error)callback_fault(image,context->arm64.elr,"native translation activation failed");
#endif
}

void efi_execution_resume_retry(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	if(!owner||!context||context->arch!=ARCH_ARM64)return;
	int error=efi_arm64_cpu_resume_image(image);
	if(error==ECANCELED)task_exit_signal(SIGKILL);
	if(error)callback_fault(image,context->arm64.elr,"native translation activation failed");
#else
	(void)binding;
	(void)owner;
	(void)context;
#endif
}

bool efi_execution_callback_return(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	uintn_t expected=efi_stub_address(image->domain,EFI_SVC_CALLBACK_RETURN)+2*sizeof(uint32_t);
	if(!image->callback_depth||context->arm64.elr!=expected)return false;
	efi_callback_frame*frame=&image->callbacks[--image->callback_depth];
	efi_status status=context->arm64.x0;
	/* A callback cannot leave a nested service continuation behind on return. */
	if(frame->interrupt)image->arm64_cpu.registers[ARM64_EMULATED_DAIF]=frame->saved_daif;
	efi_guest_restore(image,owner,context,&frame->guest);
	efi_event_complete_status(image->domain,frame->notification.event,status);
	memzero(frame,sizeof(*frame));
	return true;
#else
	(void)image;
	(void)owner;
	(void)context;
	return false;
#endif
}
