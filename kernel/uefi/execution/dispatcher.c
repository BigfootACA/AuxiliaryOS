/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-dispatcher"
#include"execution-private.h"
#ifdef CONFIG_SELFTEST
#include<kernel/tests/selftest.h>
#endif

static int dispatcher_prepare(efi_domain*domain,exec_image*prepared){
	efi_execution*image=zalloc(sizeof(*image));
	if(!image)return ENOMEM;
	image->binding.ops=&efi_execution_ops;
	image->domain=efi_domain_ref(domain);
	image->kind=EFI_EXECUTION_DISPATCHER;
	image->tpl=TPL_APPLICATION;
	prepared->binding=&image->binding;
	prepared->type=EXEC_EFI;
	prepared->mm=efi_domain_mm_get(domain);
	if(!prepared->mm)return ECANCELED;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,EFI_IMAGE_STACK_PAGES,VM_READ|VM_WRITE,&image->service_stack);
	if(status!=EFI_SUCCESS)return ENOMEM;
	prepared->entry=efi_stub_address(domain,EFI_SVC_DISPATCH_EVENTS);
	prepared->return_address=prepared->entry;
	prepared->stack=image->service_stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE;
	return 0;
}

int efi_dispatcher_ensure(efi_domain*domain){
	if(!domain)return EINVAL;
	exec_image prepared={0};
	int r=0;
	mutex_lock_uninterruptible(&domain->dispatcher_lock);
	mutex_lock_uninterruptible(&domain->lock);
	spinlock_lock(&domain->event_lock);
	bool needed=domain->state==EFI_DOMAIN_LIVE&&
		(domain->handoff!=EFI_HANDOFF_VM||domain->runtime_phase==EFI_DOMAIN_BOOT_SERVICES)&&
		!domain->dispatcher_present&&efi_event_orphans_locked(domain);
	spinlock_unlock(&domain->event_lock);
	mutex_unlock(&domain->lock);
	if(!needed)goto done;
	if((r=efi_execution_tables_create(domain)))goto done;
	if((r=dispatcher_prepare(domain,&prepared))){
		exec_image_discard(&prepared);
		goto done;
	}
	efi_execution*image=container_of(prepared.binding,efi_execution,binding);
	task*worker=user_task_create_image("efi-events",&prepared);
	if(!worker){
		r=errno?:ENOMEM;
		exec_image_discard(&prepared);
		goto done;
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	else{
		list_obj_add(&domain->images,&image->node);
		image->registered=true;
		domain->dispatcher=image;
		domain->dispatcher_task=task_get(worker);
		spinlock_lock(&domain->event_lock);
		domain->dispatcher_actor=(uintn_t)image;
		domain->dispatcher_present=true;
		domain->dispatcher_stopping=false;
		spinlock_unlock(&domain->event_lock);
	}
	mutex_unlock(&domain->lock);
	if(r){
		user_task_discard(worker);
		goto done;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	(void)task_detach(worker);
	if((r=task_start(worker)))user_task_discard(worker);
done:
	mutex_unlock(&domain->dispatcher_lock);
	return r;
}

void efi_dispatcher_stop(efi_domain*domain){
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->dispatcher)__atomic_store_n(&domain->dispatcher->stopping,true,__ATOMIC_RELEASE);
	spinlock_lock(&domain->event_lock);
	domain->dispatcher_stopping=true;
	spinlock_unlock(&domain->event_lock);
	mutex_unlock(&domain->lock);
	wait_queue_wake_all(&domain->event_wait);
	spinlock_lock(&domain->event_lock);
#ifdef CONFIG_SELFTEST
	selftest_wait wait=selftest_wait_begin("EFI dispatcher stop",__FILE__,__LINE__);
#endif
	while(domain->dispatcher_present){
#ifdef CONFIG_SELFTEST
		int r=wait_queue_wait_guarded_timeout(
			&domain->dispatcher_wait,&domain->event_lock,100
		);
		selftest_wait_check(&wait,true,"dispatcher still present");
		if(r&&r!=ETIMEDOUT){
			spinlock_unlock(&domain->event_lock);
			task_yield();
			spinlock_lock(&domain->event_lock);
		}
#else
		int r=wait_queue_wait_guarded(&domain->dispatcher_wait,&domain->event_lock);
		if(r){
			spinlock_unlock(&domain->event_lock);
			task_yield();
			spinlock_lock(&domain->event_lock);
		}
#endif
	}
	spinlock_unlock(&domain->event_lock);
}

bool efi_dispatcher_service(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	uintn_t expected=efi_stub_address(image->domain,EFI_SVC_DISPATCH_EVENTS)+2*sizeof(uint32_t);
	if(image->kind!=EFI_EXECUTION_DISPATCHER||image->callback_depth||image->call_depth||context->arm64.elr!=expected){
		context->arm64.x0=EFI_INVALID_PARAMETER;
		return true;
	}
	efi_status status=efi_event_dispatch_wait(image->domain,(uintn_t)image);
	if(status==EFI_SUCCESS){
		context->arm64.x0=EFI_SUCCESS;
		return true;
	}
	bool stopping=__atomic_load_n(&image->stopping,__ATOMIC_ACQUIRE)||!efi_event_live(image->domain);
	if(status==EFI_NOT_FOUND||stopping){
		image->returned=true;
		owner->image_status=EFI_SUCCESS;
		owner->image_status_valid=true;
		task_exit(0);
	}
	efi_execution_abort(image,context->arm64.elr,"background event dispatcher failed");
	task_exit_signal(SIGKILL);
#else
	(void)image;
	(void)owner;
	(void)context;
	return false;
#endif
}
