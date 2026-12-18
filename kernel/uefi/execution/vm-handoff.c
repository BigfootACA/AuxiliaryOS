/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vm-handoff.h"
#include"boot-exit-private.h"
#include"arm64/el1-private.h"
#include"arm64/cpu-state.h"
#include"../providers/discovery.h"
#include"../providers/provider-private.h"
#include"../domain/memory-views.h"
#include"../domain/watchdog.h"
#include<kernel/task/fd.h>
#include<kernel/time/timer.h>
#include<kernel/firmware/efi-memory-attribute.h>

efi_status efi_vm_exit_prepare(efi_execution*image,const cpu_context_aarch64*context){
	efi_domain*domain=image->domain;
	if(!image->el1||!image->el1->vcpu||image->arm64_cpu.highest_level!=ARM64_EMULATED_LEVEL_EL1)return EFI_UNSUPPORTED;
	mutex_lock_uninterruptible(&domain->lock);
	bool exclusive=domain->active==1&&!domain->aps;
	spinlock_lock(&domain->event_lock);
	exclusive=exclusive&&(!domain->boot_exit_owner||domain->boot_exit_owner==(uintn_t)image);
	if(exclusive)domain->boot_exit_owner=(uintn_t)image;
	spinlock_unlock(&domain->event_lock);
	mutex_unlock(&domain->lock);
	if(!exclusive)return EFI_NOT_READY;
	efi_status status=efi_execution_retained_prepare_for_exit(domain);
	if(status!=EFI_SUCCESS)goto unlock;
	efi_boot_exit*exit=zalloc(sizeof(*exit));
	if(!exit){status=EFI_OUT_OF_RESOURCES;goto unlock;}
	exit->image=image;
	exit->vm=true;
	exit->started=timer_read_milliseconds();
	image->boot_exit=exit;
	status=efi_execution_retained_hold_vm(domain,&exit->runtime);
	if(status!=EFI_SUCCESS)goto fail;
	exit->arena_generation=domain->arena_generation;
	exit->memory_generation=domain->memory_generation;
	if(efi_boot_exit_continuation(image,context,&exit->target)||
		efi_arm64_cpu_capture(image,&exit->target,&exit->mmu,NULL)){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	if(!image->el1->guest){
		file*input=fd_get(0),*output=fd_get(1);
		image->el1->guest=arm64_guest_machine_create(image->el1->domain->vm,image->el1->vcpu,&efi_vm_layout,input,output);
		file_unref(input);file_unref(output);
		if(!image->el1->guest){status=EFI_OUT_OF_RESOURCES;goto fail;}
	}
#ifdef CONFIG_SELFTEST
	if(domain->vm_test_prepare_failure){
		domain->vm_test_prepare_failure=false;
		status=EFI_OUT_OF_RESOURCES;
		goto fail;
	}
#endif
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=(uintn_t)image;
	spinlock_unlock(&domain->event_lock);
	return EFI_SUCCESS;
fail:
	efi_boot_exit_release(image);
unlock:
	if(!image->boot_exit){
		spinlock_lock(&domain->event_lock);
		if(domain->boot_exit_owner==(uintn_t)image)domain->boot_exit_owner=0;
		spinlock_unlock(&domain->event_lock);
	}
	return status;
}

bool efi_vm_exit_continue(efi_execution*image,efi_status*status){
	efi_boot_exit*exit=image->boot_exit;
	efi_domain*domain=image->domain;
	spinlock_lock(&domain->event_lock);
	bool pending=false;
	for(list*l=list_first(domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->grouped&&(
			!memcmp(&event->group,&gEfiEventBeforeExitBootServicesGuid,sizeof(event->group))||
			!memcmp(&event->group,&gEfiEventExitBootServicesGuid,sizeof(event->group)))&&
			(event->queued||event->running)){pending=true;break;}
	}
	bool callbacks=domain->callback_active>image->callback_depth;
	spinlock_unlock(&domain->event_lock);
	if(pending)return false;
	if(callbacks){*status=EFI_NOT_READY;goto fail;}
	mutex_lock_uninterruptible(&domain->lock);
	bool changed=exit->arena_generation!=domain->arena_generation||
		exit->memory_generation!=domain->memory_generation;
	mutex_unlock(&domain->lock);
	if(changed){
		*status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	spinlock_lock(&domain->event_lock);
	bool exit_notifications_sent=domain->boot_exit_exit_notifications_sent;
	spinlock_unlock(&domain->event_lock);
	if(!exit_notifications_sent){
		if(efi_arm64_cpu_finalize(domain)||
			efi_arm64_cpu_capture(image,&exit->target,&exit->mmu,NULL)){
			*status=EFI_INVALID_PARAMETER;
			goto fail;
		}
		uintn_t key;
		*status=efi_execution_retained_arm(exit->runtime,KEXEC_LEVEL_EL1,&key);
		if(*status!=EFI_SUCCESS)goto fail;
		if(key!=exit->key||!efi_domain_map_key_current(domain,key)){
			*status=EFI_INVALID_PARAMETER;
			goto fail;
		}
		if(!efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING)){
			*status=EFI_ABORTED;
			goto fail;
		}
		efi_boot_exit_signal_exit_notifications(domain);
		return false;
	}
	efi_domain_reset_memory_cache(domain);
	if(!efi_domain_map_key_current(domain,exit->key)){
		*status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	if(!efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_EXITING,EFI_DOMAIN_RUNTIME)){
		*status=EFI_ABORTED;
		goto fail;
	}
#ifdef CONFIG_SELFTEST
	if(domain->vm_test_activation_failure){
		domain->vm_test_activation_failure=false;
		efi_domain_runtime_phase_restore(domain,EFI_DOMAIN_EXITING);
		*status=EFI_DEVICE_ERROR;
		goto fail;
	}
#endif
	if(!efi_execution_retained_activate(exit->runtime)){
		efi_domain_runtime_phase_restore(domain,EFI_DOMAIN_EXITING);
		*status=EFI_DEVICE_ERROR;
		goto fail;
	}
	efi_provider_discovery_stop(domain);
	efi_dispatcher_stop(domain);
	(void)efi_watchdog_set(domain,0,0,NULL,0);
	log_info("EFI VM Runtime %llu handed off to its EL1 vCPU",(unsigned long long)domain->id);
	*status=EFI_SUCCESS;
	return true;
fail:
	efi_boot_exit_release(image);
	return true;
}

void efi_vm_run(efi_execution*image,task*owner,cpu_context*context){
	efi_el1_thread*thread=image->el1;
	efi_domain*domain=image->domain;
	int error=arm64_guest_machine_start(thread->guest,&image->arm64_pmu);
	/* Boot-services pages can be reused only inside the owned RAM arena. */
	if(!error)error=mm_protect_pinned(domain->physical_mm,mm_pinned_phys(domain->memory),
		mm_pinned_size(domain->memory),EFI_PRIVATE_RAM_ACCESS);
	mutex_lock_uninterruptible(&domain->lock);
	for(list*l=list_first(domain->regions);!error&&l;l=list_next(l)){
		container_val(region,l,efi_memory_region,node);
		if(region->type==efi_rs_code||region->type==efi_rs_data)continue;
		error=mm_protect_pinned(domain->physical_mm,mm_pinned_phys(region->memory),
			mm_pinned_size(region->memory),EFI_PRIVATE_RAM_ACCESS);
	}
	mutex_unlock(&domain->lock);
	if(!error)error=virt_identity_memory_refresh(thread->domain->memory);
	if(error)log_warn("EFI VM activation failed: %d",error);
	uint64_t deadline=timer_read_milliseconds()+domain->vm_timeout_ms;
	arm64_guest_result result=ARM64_GUEST_RUNNING;
	while(!error&&result==ARM64_GUEST_RUNNING){
		bool provider_exit=false;
		if(!efi_event_live(domain)){error=ECANCELED;break;}
		if(timer_read_milliseconds()>=deadline){error=ETIMEDOUT;break;}
		if(owner->need_resched)task_yield();
		error=arm64_guest_machine_run(thread->guest,&result,&provider_exit);
		if(!error&&provider_exit&&context->arch==ARCH_ARM64){
			arm64_native_state state;
			error=virt_vcpu_get_state(thread->vcpu,&state,sizeof(state));
			if(!error&&state.x[8]==EFI_SVC_PROVIDER_METHOD){
				bool stack=(state.pstate&ARM64_EMULATED_MODE_MASK)==ARM64_NATIVE_PSTATE_EL1H;
				uintn_t sp=stack?state.sp_el1:state.sp_el0;
				efi_status result_status=efi_provider_invoke_guest(
					domain,state.x[9],state.x[10],state.x,sp
				);
				state.x[0]=result_status;
				state.x[8]=state.x[9]=state.x[10]=0;
				error=virt_vcpu_set_state(thread->vcpu,&state,sizeof(state));
			}else if(!error){
				log_warn("EFI VM Runtime %llu rejected provider HVC x8=%#llx",
					(unsigned long long)domain->id,(unsigned long long)state.x[8]);
				state.x[0]=EFI_INVALID_PARAMETER;
				state.x[8]=state.x[9]=state.x[10]=0;
				error=virt_vcpu_set_state(thread->vcpu,&state,sizeof(state));
			}
		}
		if(error==EAGAIN||error==EBUSY){
			if(virt_vm_memory_revoked(thread->domain->vm)){
				do{
					if(!efi_event_live(domain)){error=ECANCELED;break;}
					if(timer_read_milliseconds()>=deadline){error=ETIMEDOUT;break;}
#ifdef CONFIG_SELFTEST
					domain->vm_test_refresh_attempts++;
					if(domain->vm_test_refresh_failures){
						domain->vm_test_refresh_failures--;
						error=EAGAIN;
					}else
#endif
					error=virt_identity_memory_refresh(thread->domain->memory);
					if(!error&&virt_vm_memory_revoked(thread->domain->vm))error=EAGAIN;
					if(error==EAGAIN||error==EBUSY)task_yield();
				}while(error==EAGAIN||error==EBUSY);
				if(error)break;
			}else error=0;
			task_yield();
		}
	}
	if(!error&&result!=ARM64_GUEST_SHUTDOWN)error=EIO;
	if(error)log_warn("EFI VM Runtime %llu reclaimed: %s",(unsigned long long)domain->id,strerror(error));
	else log_info("EFI VM Runtime %llu guest shutdown",(unsigned long long)domain->id);
	(void)context;
	owner->image_status=error==ETIMEDOUT?EFI_TIMEOUT:error==EACCES?EFI_ACCESS_DENIED:error?EFI_DEVICE_ERROR:EFI_SUCCESS;
	owner->image_status_valid=true;
	image->returned=true;
	efi_domain_begin_abort(domain);
	task_exit(error?1:0);
}
