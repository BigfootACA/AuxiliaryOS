/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-exec"
#include"execution-private.h"

void efi_execution_abort(efi_execution*image,uint64_t pc,const char*reason){
	efi_domain*domain=image->domain;
	bool report;
	efi_domain_begin_abort(domain);
	mutex_lock_uninterruptible(&domain->lock);
	report=!image->terminating;
	mutex_unlock(&domain->lock);
	if(report){
		log_warn(
			"Runtime %"FMT_U64" generation %"FMT_U64" image 0x%"FMT_HN" PC 0x%"FMT_H64": %s",
			domain->id,domain->generation,image->base,pc,reason
		);
	}
	for(;;){
		task*target=NULL;
		list*l;
		mutex_lock_uninterruptible(&domain->lock);
		if((l=list_first(domain->images)))do{
			container_val(member,l,efi_execution,node);
			if(member->terminating)continue;
			member->terminating=true;
			if(member->owner&&member->owner!=task_current()){
				target=task_get(member->owner);
				break;
			}
		}while((l=list_next(l)));
		mutex_unlock(&domain->lock);
		if(!target)break;
		signal_send(target,SIGKILL,SI_KERNEL,0);
		task_put(target);
	}
}

int efi_domain_terminate(efi_domain*domain){
	if(!domain)return EINVAL;
	efi_domain_begin_abort(domain);
	for(;;){
		task*target=NULL;
		list*l;
		mutex_lock_uninterruptible(&domain->lock);
		if((l=list_first(domain->images)))do{
			container_val(image,l,efi_execution,node);
			if(image->terminating||!image->owner)continue;
			image->terminating=true;
			target=task_get(image->owner);
			break;
		}while((l=list_next(l)));
		bool empty=!domain->active;
		mutex_unlock(&domain->lock);
		if(!target){
			if(empty)(void)efi_domain_destroy(domain);
			return 0;
		}
		signal_send(target,SIGKILL,SI_KERNEL,0);
		task_put(target);
	}
}

static int attach(exec_binding*binding,task*owner){
	efi_execution*image=container_of(binding,efi_execution,binding);
	efi_domain*domain=image->domain;
	int r=0;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE||image->owner)r=ECANCELED;
	else{
		image->owner=task_get(owner);
		domain->active++;
		efi_event_tpl_change(domain,0,image->tpl);
		image->tpl_registered=true;
	}
	mutex_unlock(&domain->lock);
	return r;
}

static void release(exec_binding*binding,task*owner){
	efi_execution*image=container_of(binding,efi_execution,binding);
	efi_domain*domain=image->domain;
	task*pin=NULL;
	bool dead;
	if(!domain){
		free(image);
		return;
	}
	if(owner&&!image->returned)efi_execution_abort(image,owner->user_entry,"execution terminated");
	efi_execution_callbacks_release(image);
	efi_events_remove_owner(domain,(uintn_t)image);
	if(image->tpl_registered){
		efi_event_tpl_change(domain,image->tpl,0);
		image->tpl_registered=false;
	}
	if(image->metadata)efi_protocol_remove_handle(domain,image->metadata);
	mutex_lock_uninterruptible(&domain->lock);
	if(image->registered)list_obj_strip(&domain->images,&image->node);
	if(image->owner){
		pin=image->owner;
		image->owner=NULL;
		domain->active--;
	}
	dead=domain->state==EFI_DOMAIN_DYING&&!domain->active;
	mutex_unlock(&domain->lock);
	if(image->metadata)efi_domain_free_owned(domain,image->metadata,1);
	if(image->details)efi_domain_free_owned(domain,image->details,image->detail_pages);
	if(image->stack)efi_domain_free_owned(domain,image->stack,EFI_IMAGE_STACK_PAGES);
	if(image->allocation)efi_domain_free_owned(domain,image->allocation,image->pages);
	if(dead)efi_domain_destroy(domain);
	if(pin)task_put(pin);
	efi_domain_unref(domain);
	free(image);
}

static bool fault(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	(void)owner;
	if(efi_execution_emulate_register(image,context))return true;
	efi_execution_abort(image,context->arm64.elr,"unrecoverable EL0 exception");
	task_exit_signal(SIGSEGV);
#else
	(void)binding;
	(void)owner;
	(void)context;
	return false;
#endif
}

const exec_binding_ops efi_execution_ops={
	.attach=attach,
	.release=release,
	.syscall=efi_execution_syscall,
	.fault=fault,
	.resume=efi_execution_resume,
};
