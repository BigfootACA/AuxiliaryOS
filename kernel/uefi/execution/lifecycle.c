/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-exec"
#include"execution-private.h"
#include"../domain/private.h"
#include"../providers/provider-private.h"
#include<kernel/ns/capable.h>
#include<platform.h>
#include"virtual.h"
#if defined(HAVE_cpu_context_aarch64)
#include"arm64/thread-state.h"
#include"arm64/cpu-state.h"
#include<reference/esr.h>
#endif
#if defined(HAVE_cpu_context_aarch64)
#include"boot-exit-private.h"
#include"service-trace.h"
#endif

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
			domain->id,domain->generation,image->current?image->current->base:0,pc,reason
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

/* The ids an image is run with are settled after its Runtime was: they have to be those it was chosen for. */
static int confirm(exec_binding*binding,const perm_cred*cred){
	efi_execution*image=container_of(binding,efi_execution,binding);
	if(image->kind!=EFI_EXECUTION_IMAGE||image->explicit_domain)return 0;
	bool same=image->domain->private?efi_private_for(image->domain,cred):efi_domain_shared(cred);
	return same?0:EAGAIN;
}

static int attach(exec_binding*binding,task*owner){
	efi_execution*image=container_of(binding,efi_execution,binding);
	efi_domain*domain=image->domain;
	int r=0;
#if defined(HAVE_cpu_context_aarch64)
	if((r=efi_arm64_cpu_bind(image)))return r;
#endif
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->handoff==EFI_HANDOFF_VM){
		spinlock_lock(&domain->event_lock);
		bool exiting=domain->boot_exit_owner||domain->runtime_phase!=EFI_DOMAIN_BOOT_SERVICES;
		spinlock_unlock(&domain->event_lock);
		if(exiting){
			mutex_unlock(&domain->lock);
			return EBUSY;
		}
	}
	if(domain->state!=EFI_DOMAIN_LIVE||image->owner)r=ECANCELED;
	else{
#if defined(HAVE_cpu_context_aarch64)
		r=efi_arm64_cpu_thread_init(image);
		if(r)goto done;
		uint64_t counter=arm_read_cntvct();
		uint32_t frequency=(uint32_t)arm_read_cntfrq();
		r=arm64_emulated_pmu_init(&image->arm64_pmu,counter,frequency,ARM64_EMULATED_PMU_CYCLE_HZ);
		if(r)goto done;
		(void)arm64_emulated_pmu_write(&image->arm64_pmu,ARM64_EMULATED_PMCR,counter,ARM64_EMULATED_PMCR_ENABLE);
		(void)arm64_emulated_pmu_write(&image->arm64_pmu,ARM64_EMULATED_PMCNTENSET,counter,ARM64_EMULATED_PMU_CYCLE_MASK);
#endif
		image->owner=task_get(owner);
		image->handoff_authorized=image->explicit_domain&&task_capable(owner,NS_CAP_SYS_BOOT);
		if(image->root)image->root->calls++;
		if(image->kind==EFI_EXECUTION_DISPATCHER)domain->dispatchers++;
		else if(image->kind==EFI_EXECUTION_AP)domain->aps++;
		else{
			domain->active++;
			spinlock_lock(&domain->event_lock);
			domain->foreground++;
			spinlock_unlock(&domain->event_lock);
		}
		efi_event_tpl_change(domain,0,image->tpl);
		image->tpl_registered=true;
	}
done:
	mutex_unlock(&domain->lock);
	if(!r&&image->kind==EFI_EXECUTION_IMAGE){
		r=efi_console_bind_input(image);
		if(r)return r;
		int foreground=efi_providers_foreground(domain);
		if(foreground)log_warn("Runtime %"FMT_U64" foreground device activation failed: %s",domain->id,strerror(foreground));
	}
	if(!r)wait_queue_wake_all(&domain->event_wait);
#if defined(__aarch64__)
	if(!r)r=efi_el1_bind(image);
#endif
	if(r)efi_console_unbind_input(image);
	return r;
}

static void release(exec_binding*binding,task*owner){
	efi_execution*image=container_of(binding,efi_execution,binding);
#if defined(HAVE_cpu_context_aarch64)
	efi_boot_exit_release(image);
#endif
	efi_domain*domain=image->domain;
	task*pin=NULL;
	task*worker_pin=NULL;
	bool dead;
	if(!domain){
		free(image);
		return;
	}
	bool stopped=(image->kind==EFI_EXECUTION_DISPATCHER&&(__atomic_load_n(&image->stopping,__ATOMIC_ACQUIRE)||!efi_event_live(domain)))||
		(image->kind==EFI_EXECUTION_AP&&(image->ap_stopping||image->returned||!efi_event_live(domain)));
	if(owner&&!image->returned&&!stopped)efi_execution_abort(image,owner->user_entry,"execution terminated");
	if(image->kind==EFI_EXECUTION_AP)efi_mp_execution_release(image);
#if defined(__aarch64__)
	efi_el1_release(image);
#endif
	efi_execution_callbacks_release(image);
	efi_console_unbind_input(image);
	if(image->tpl_registered){
		efi_event_tpl_change(domain,image->tpl,0);
		image->tpl_registered=false;
	}
	efi_execution_images_release(image);
	/* Only successful resident drivers can still own events at this point. */
	efi_events_reassign_owner(domain,(uintn_t)image,0);
	if(image->service_stack)efi_domain_free_owned(domain,image->service_stack,EFI_IMAGE_STACK_PAGES);
	mutex_lock_uninterruptible(&domain->lock);
	if(image->registered)list_obj_strip(&domain->images,&image->node);
	if(image->owner){
		pin=image->owner;
		image->owner=NULL;
		if(image->kind==EFI_EXECUTION_DISPATCHER)domain->dispatchers--;
		else if(image->kind==EFI_EXECUTION_AP)domain->aps--;
		else{
			domain->active--;
			spinlock_lock(&domain->event_lock);
			domain->foreground--;
			spinlock_unlock(&domain->event_lock);
		}
	}
	if(domain->dispatcher==image){
		domain->dispatcher=NULL;
		worker_pin=domain->dispatcher_task;
		domain->dispatcher_task=NULL;
		spinlock_lock(&domain->event_lock);
		domain->dispatcher_actor=0;
		domain->dispatcher_present=false;
		spinlock_unlock(&domain->event_lock);
	}
	if(image->prepared)domain->prepared--;
	dead=domain->state==EFI_DOMAIN_DYING&&!domain->active&&!domain->prepared&&!domain->dispatchers&&!domain->aps;
	/* It was made for this image, also when that never came to run. */
	bool ends=domain->private&&image->kind==EFI_EXECUTION_IMAGE&&!domain->active&&!domain->prepared;
	mutex_unlock(&domain->lock);
	wait_queue_wake_all(&domain->event_wait);
	wait_queue_wake_all(&domain->dispatcher_wait);
	if(ends)(void)efi_domain_terminate(domain);
	else if((owner||image->prepared)&&image->kind!=EFI_EXECUTION_AP){
		/* What gave up on a Runtime that ended was refused while this was prepared. */
		if(dead)efi_domain_destroy(domain);
		else if(owner)(void)efi_dispatcher_ensure(domain);
	}
	if(worker_pin)task_put(worker_pin);
	if(pin)task_put(pin);
	efi_domain_unref(domain);
	free(image);
}

static bool fault(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	efi_execution*image=container_of(binding,efi_execution,binding);
	(void)owner;
	uint64_t pc=context->arm64.elr,start=arm_read_cntvct();
	uint32_t instruction=0;
	if(efi_execution_emulate_trapped(image,context,&instruction)){
		efi_service_trace_count(image,EFI_TRACE_EVENT_REGISTER,context,pc,arm_read_cntvct()-start);
		efi_arm64_patch_note(image,pc,instruction);
		return true;
	}
	efi_service_trace_exception(image,context);
	if(efi_arm64_exception_route(image,&context->arm64))return true;
	efi_execution_report(image,context,"unrecoverable EL0 exception");
	if(image->kind==EFI_EXECUTION_AP)__atomic_store_n(&image->ap_stopping,true,__ATOMIC_RELEASE);
	else efi_execution_abort(image,context->arm64.elr,"unrecoverable EL0 exception");
	task_exit_signal(SIGSEGV);
#else
	(void)binding;
	(void)owner;
	(void)context;
	return false;
#endif
}

static bool memory_fault(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	(void)owner;
	efi_execution*image=container_of(binding,efi_execution,binding);
	efi_service_trace_count(image,EFI_TRACE_EVENT_MEMORY_FAULT,context,context->arm64.elr,0);
	if(efi_arm64_patch_write_fault(image,context))return true;
	if(efi_arm64_serial_fault(image,context))return true;
	return efi_arm64_cpu_memory_fault(image,context);
#else
	(void)binding;
	(void)owner;
	(void)context;
	return false;
#endif
}

static int memory_access(exec_binding*binding,task*owner,mm_struct*mm,const exec_memory_access*access){
#if defined(HAVE_cpu_context_aarch64)
	(void)owner;
	return efi_arm64_cpu_memory_access(container_of(binding,efi_execution,binding),mm,access);
#else
	(void)binding;
	(void)owner;
	(void)mm;
	(void)access;
	return ENOSYS;
#endif
}

static bool owns_syscall(const exec_binding*binding,const task*owner,const cpu_context*context){
	(void)binding;(void)owner;
#if defined(HAVE_cpu_context_aarch64)
	esr_data esr={.value=context->arm64.esr};
	return context->arch==ARCH_ARM64&&esr.EC==ESR_EC_SVC_AARCH64;
#else
	(void)context;
	return false;
#endif
}

static exec_fast_result fast_trap(exec_binding*binding,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	(void)owner;
	return efi_arm64_patch_trap(container_of(binding,efi_execution,binding),context);
#else
	(void)binding;
	(void)owner;
	(void)context;
	return EXEC_FAST_NONE;
#endif
}

const exec_binding_ops efi_execution_ops={
	.confirm=confirm,
	.attach=attach,
	.release=release,
	.owns_syscall=owns_syscall,
	.syscall=efi_execution_syscall,
	.fault=fault,
	.fast_trap=fast_trap,
	.resume=efi_execution_resume,
	.resume_retry=efi_execution_resume_retry,
	.memory_fault=memory_fault,
	.memory_access=memory_access,
};
