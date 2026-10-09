/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<platform.h>

void efi_execution_tpl(efi_execution*image,efi_tpl tpl){
	if(image->tpl_registered)efi_event_tpl_change(image->domain,image->tpl,tpl);
	image->tpl=tpl;
}

void efi_execution_callbacks_release(efi_execution*image){
	free(image->continuation.handles);
	memzero(&image->continuation,sizeof(image->continuation));
	while(image->callback_depth){
		efi_callback_frame*frame=&image->callbacks[--image->callback_depth];
		free(frame->continuation.handles);
		efi_event_complete(image->domain,frame->notification.event);
		memzero(frame,sizeof(*frame));
	}
	efi_event_dispatch_idle(image->domain,(uintn_t)image);
}

#if defined(HAVE_cpu_context_aarch64)
static bool callback_address_valid(mm_struct*mm,uintn_t address){
	bool valid=false;
	if(!address||(address&3))return false;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start<=address&&address<area->end){
			valid=!!(area->prot&VM_EXEC);
			break;
		}
	}
	spinlock_unlock(&mm->lock);
	return valid;
}

static void callback_fault(efi_execution*image,uintn_t pc,const char*reason){
	efi_execution_abort(image,pc,reason);
	task_exit_signal(SIGSEGV);
}
#endif

void efi_execution_resume(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	if(!owner||!context||context->arch!=ARCH_ARM64)return;
	cpu_context_aarch64*cpu=&context->arm64;
	for(;;){
		if(!efi_event_live(image->domain))task_exit_signal(SIGKILL);
		if(image->continuation.type!=EFI_EVENT_CONTINUE_NONE){
			efi_status status;
			if(efi_service_event_continue(image,&status))cpu->x0=status;
		}
		efi_event_notification notification;
		if(efi_event_take(image->domain,(uintn_t)image,&notification)){
			if(image->callback_depth>=EFI_CALLBACK_DEPTH){
				efi_event_complete(image->domain,notification.event);
				callback_fault(image,cpu->elr,"event callback nesting limit exceeded");
			}
			if(!callback_address_valid(image->domain->mm,notification.function)){
				efi_event_complete(image->domain,notification.event);
				callback_fault(image,notification.function,"event callback is not executable");
			}
			efi_callback_frame*frame=&image->callbacks[image->callback_depth++];
			frame->cpu=*cpu;
			frame->tpl=image->tpl;
			frame->tls=owner->user_tls;
			frame->notification=notification;
			frame->continuation=image->continuation;
			memzero(&image->continuation,sizeof(image->continuation));
			efi_execution_tpl(image,notification.tpl);
			cpu->x0=notification.handle;
			cpu->x1=notification.context;
			cpu->elr=notification.function;
			cpu->lr=efi_stub_address(image->domain,EFI_SVC_CALLBACK_RETURN);
			return;
		}
		if(image->continuation.type==EFI_EVENT_CONTINUE_NONE){
			if(!image->callback_depth)efi_event_dispatch_idle(image->domain,(uintn_t)image);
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

bool efi_execution_callback_return(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	uintn_t expected=efi_stub_address(image->domain,EFI_SVC_CALLBACK_RETURN)+2*sizeof(uint32_t);
	if(!image->callback_depth||context->arm64.elr!=expected)return false;
	efi_callback_frame*frame=&image->callbacks[--image->callback_depth];
	/* A callback cannot leave a nested service continuation behind on return. */
	free(image->continuation.handles);
	context->arm64=frame->cpu;
	image->continuation=frame->continuation;
	owner->user_tls=frame->tls;
	arm_write_tpidr(frame->tls);
	efi_execution_tpl(image,frame->tpl);
	efi_event_complete(image->domain,frame->notification.event);
	memzero(frame,sizeof(*frame));
	return true;
#else
	(void)image;
	(void)owner;
	(void)context;
	return false;
#endif
}
