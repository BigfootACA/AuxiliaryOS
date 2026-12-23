/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-exit-private.h"
#include"retained-binding-private.h"
#include<kernel/core/cmdline.h>
#include<kernel/mm/inventory.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/ns/capable.h>
#include<kernel/time/timer.h>
#include"arm64/cpu-state.h"
#include"arm64/el1-private.h"
#include"service-trace.h"
#include"vm-handoff.h"
#include"handoff-results.h"
#include<kernel/firmware/efi-memory-attribute.h>

int efi_boot_exit_continuation(const efi_execution*image,const cpu_context_aarch64*cpu,kexec_target*target){
	*target=(kexec_target){
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=efi_arm64_cpu_current_level(image)==ARM64_STAGE1_EL2?KEXEC_LEVEL_EL2:KEXEC_LEVEL_EL1,
		.pc=cpu->elr,
		.sp=cpu->sp,
		.condition=cpu->spsr&UINT64_C(0xf0000000),
		.fpsr=cpu->fpsr,
		.fpcr=cpu->fpcr,
	};
	memcpy(target->registers,cpu->gregs,sizeof(target->registers));
	memcpy(target->vectors,cpu->vregs,sizeof(target->vectors));
	target->registers[0]=EFI_SUCCESS;
	return 0;
}

bool efi_boot_exit_runtime_level_supported(kexec_execution_level level){
	return level==KEXEC_LEVEL_EL1||level==KEXEC_LEVEL_EL2;
}

static bool retained_identity(efi_execution*image,arm64_stage1_level level,uint64_t address,size_t size,uint32_t permissions){
	if(!image||!image->domain||!size||address>UINT64_MAX-size)return false;
	uint64_t first=address&~(uint64_t)(PAGE_SIZE-1),end=address+size;
	if(end>UINT64_MAX-(PAGE_SIZE-1))return false;
	end=(end+PAGE_SIZE-1)&~(uint64_t)(PAGE_SIZE-1);
	uint64_t physical_mask=ARM64_STAGE1_PA_MASK&~(uint64_t)(PAGE_SIZE-1);
	for(uint64_t page=first;page<end;page+=PAGE_SIZE){
		uint64_t par=0;
		int error=efi_arm64_cpu_translate_level(image->domain,level,page,(arm64_stage1_access)permissions,level,false,&par);
		if(error||(par&1)||((par&physical_mask)!=(page&physical_mask)))return false;
		if(page>UINT64_MAX-PAGE_SIZE)break;
	}
	return true;
}

static bool retained_denied(efi_execution*image,arm64_stage1_level level,uint64_t address,size_t size,uint32_t permissions){
	if(!image||!image->domain||!size||address>UINT64_MAX-size)return false;
	uint64_t first=address&~(uint64_t)(PAGE_SIZE-1),end=address+size;
	if(end>UINT64_MAX-(PAGE_SIZE-1))return false;
	end=(end+PAGE_SIZE-1)&~(uint64_t)(PAGE_SIZE-1);
	for(uint64_t page=first;page<end;page+=PAGE_SIZE){
		if(efi_arm64_cpu_probe_level(image,level,page,PAGE_SIZE,permissions)==0)return false;
		if(page>UINT64_MAX-PAGE_SIZE)break;
	}
	return true;
}

bool efi_boot_exit_verify_retained(efi_boot_exit*exit,const char**reason){
	const char*failure="retained binding, runtime, or vector base is missing";
	if(!exit||!exit->image||!exit->runtime||!exit->mmu.vbar)goto fail;
	arm64_stage1_level level=exit->target.level==KEXEC_LEVEL_EL2?ARM64_STAGE1_EL2:ARM64_STAGE1_EL1;
	efi_retained_state*retained=exit->runtime->runtime->state;
	uint64_t state=mm_pinned_phys(exit->runtime->runtime->data);
	size_t state_bytes=sizeof(*retained);
	uint64_t code=retained->code;
	size_t code_bytes=retained->code_bytes;
	uint64_t dispatch=retained->dispatch;
	size_t dispatch_bytes=retained->dispatch_bytes;
	uint64_t dispatch_state=retained->dispatch_state;
	uint64_t page=efi_execution_retained_vectors(exit->runtime)&~(uint64_t)(EFI_RETAINED_PAGE_SIZE-1);
	if(!page){
		failure="retained vector page is missing";
		goto fail;
	}
	uint64_t wrappers=exit->runtime->runtime->state->wrappers;
	uint64_t stubs=exit->runtime->domain->stubs;
	uint64_t stub_targets=(stubs&~(uint64_t)(EFI_RETAINED_PAGE_SIZE-1))+EFI_RETAINED_PAGE_SIZE;
	for(;;){
		if(efi_arm64_cpu_probe_level(exit->image,level,page,EFI_RETAINED_PAGE_SIZE,VM_READ|VM_EXEC)){
			failure="retained vector page is not RX";
			goto fail;
		}
		if(!retained_denied(exit->image,level,page,EFI_RETAINED_PAGE_SIZE,VM_WRITE)){
			failure="retained vector page is writable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,wrappers,
			EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE,VM_READ|VM_EXEC)){
			failure="retained wrappers are not RX";
			goto fail;
		}
		if(!retained_denied(exit->image,level,wrappers,
			EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE,VM_WRITE)){
			failure="retained wrappers are writable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,code,code_bytes,VM_READ|VM_EXEC)){
			failure="retained code is not RX";
			goto fail;
		}
		if(!retained_denied(exit->image,level,code,code_bytes,VM_WRITE)){
			failure="retained code is writable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,dispatch,dispatch_bytes,VM_READ|VM_WRITE)){
			failure="retained dispatch data is not RW";
			goto fail;
		}
		if(!retained_denied(exit->image,level,dispatch,dispatch_bytes,VM_EXEC)){
			failure="retained dispatch data is executable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,VM_READ|VM_WRITE)){
			failure="retained dispatch state is not RW";
			goto fail;
		}
		if(!retained_denied(exit->image,level,dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,VM_EXEC)){
			failure="retained dispatch state is executable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,state,state_bytes,VM_READ|VM_WRITE)){
			failure="retained state is not RW";
			goto fail;
		}
		if(!retained_denied(exit->image,level,state,state_bytes,VM_EXEC)){
			failure="retained state is executable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,stubs,EFI_RETAINED_METHOD_COUNT*EFI_STUB_SIZE,VM_READ|VM_EXEC)){
			failure="retained stubs are not RX";
			goto fail;
		}
		if(!retained_denied(exit->image,level,stubs,EFI_RETAINED_METHOD_COUNT*EFI_STUB_SIZE,VM_WRITE)){
			failure="retained stubs are writable";
			goto fail;
		}
		if(efi_arm64_cpu_probe_level(exit->image,level,stub_targets,EFI_RETAINED_PAGE_SIZE,VM_READ|VM_WRITE)){
			failure="retained stub targets are not RW";
			goto fail;
		}
		if(!retained_denied(exit->image,level,stub_targets,EFI_RETAINED_PAGE_SIZE,VM_EXEC)){
			failure="retained stub targets are executable";
			goto fail;
		}
		if(!retained_identity(exit->image,level,page,EFI_RETAINED_PAGE_SIZE,ARM64_STAGE1_READ)){
			failure="retained vector page is not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,wrappers,
			EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE,ARM64_STAGE1_READ)){
			failure="retained wrappers are not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,code,code_bytes,ARM64_STAGE1_READ)){
			failure="retained code is not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,dispatch,dispatch_bytes,ARM64_STAGE1_WRITE)){
			failure="retained dispatch data is not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,dispatch_state,EFI_RETAINED_DISPATCH_STATE_BYTES,ARM64_STAGE1_WRITE)){
			failure="retained dispatch state is not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,stubs,EFI_RETAINED_METHOD_COUNT*EFI_STUB_SIZE,ARM64_STAGE1_READ)){
			failure="retained stubs are not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,stub_targets,EFI_RETAINED_PAGE_SIZE,ARM64_STAGE1_WRITE)){
			failure="retained stub targets are not identity mapped";
			goto fail;
		}
		if(!retained_identity(exit->image,level,state,state_bytes,ARM64_STAGE1_WRITE)){
			failure="retained state is not identity mapped";
			goto fail;
		}
		for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++){
			uint64_t variable_page=retained->variable_pages[i];
			if(efi_arm64_cpu_probe_level(exit->image,level,variable_page,EFI_RETAINED_PAGE_SIZE,VM_READ|VM_WRITE)){
				failure="retained variable page is not RW";
				goto fail;
			}
			if(!retained_denied(exit->image,level,variable_page,EFI_RETAINED_PAGE_SIZE,VM_EXEC)){
				failure="retained variable page is executable";
				goto fail;
			}
			if(!retained_identity(exit->image,level,variable_page,EFI_RETAINED_PAGE_SIZE,ARM64_STAGE1_WRITE)){
				failure="retained variable page is not identity mapped";
				goto fail;
			}
		}
		if(level==ARM64_STAGE1_EL1)break;
		level=ARM64_STAGE1_EL1;
	}
	if(reason)*reason=NULL;
	return true;
fail:
	if(reason)*reason=failure;
	return false;
}

void efi_boot_exit_release(efi_execution*image){
	efi_boot_exit*exit=image?image->boot_exit:NULL;
	if(!exit)return;
	image->boot_exit=NULL;
	efi_variables_thaw(image->domain);
	spinlock_lock(&image->domain->event_lock);
	if(image->domain->boot_exit_owner==(uintn_t)image){
		image->domain->boot_exit_owner=0;
		image->domain->boot_exit_exit_notifications_sent=false;
	}
	spinlock_unlock(&image->domain->event_lock);
	(void)efi_domain_runtime_phase_enter(image->domain,EFI_DOMAIN_EXITING,EFI_DOMAIN_BOOT_SERVICES);
	if(exit->architecture_held)efi_arm64_cpu_unseal(image->domain);
	if(exit->plan)(void)kexec_plan_destroy(exit->plan);
	if(exit->runtime)efi_execution_retained_release(exit->runtime);
	free(exit);
}

void efi_boot_exit_signal_notifications(efi_domain*domain){
	bool signal=false;
	if(!domain)return;
	spinlock_lock(&domain->event_lock);
	if(!domain->boot_exit_notifications_sent){
		domain->boot_exit_notifications_sent=true;
		signal=true;
	}
	spinlock_unlock(&domain->event_lock);
	if(!signal)return;
	efi_events_signal_group(domain,&gEfiEventBeforeExitBootServicesGuid);
}

void efi_boot_exit_signal_exit_notifications(efi_domain*domain){
	bool signal=false;
	if(!domain)return;
	spinlock_lock(&domain->event_lock);
	if(!domain->boot_exit_exit_notifications_sent){
		domain->boot_exit_exit_notifications_sent=true;
		signal=true;
	}
	spinlock_unlock(&domain->event_lock);
	if(!signal)return;
	efi_variables_freeze(domain);
	efi_events_signal_group(domain,&gEfiEventExitBootServicesGuid);
}

void efi_boot_exit_check_layout(efi_execution*image){
	efi_boot_exit*exit=image?image->boot_exit:NULL;
	if(!exit)return;
	mutex_lock_uninterruptible(&image->domain->lock);
	bool changed=exit->arena_generation!=image->domain->arena_generation||
		exit->memory_generation!=image->domain->memory_generation;
	mutex_unlock(&image->domain->lock);
	/* A new arena can require more firmware table pages than were held by
	 * this plan. Cancel before CPU resume refreshes those sealed tables;
	 * cancellation may wake other members of this Runtime. */
	if(changed)efi_boot_exit_release(image);
}

static int drain_callbacks(efi_execution*image){
	efi_domain*domain=image->domain;
	uint64_t deadline=timer_read_milliseconds()+1000;
	spinlock_lock(&domain->event_lock);
	while(domain->callback_active>image->callback_depth){
		uint64_t now=timer_read_milliseconds();
		if(!efi_event_live(domain)||now>=deadline){
			spinlock_unlock(&domain->event_lock);
			return efi_event_live(domain)?ETIMEDOUT:ECANCELED;
		}
		int error=wait_queue_wait_guarded_timeout(&domain->event_wait,&domain->event_lock,deadline-now);
		if(error&&error!=ETIMEDOUT){
			spinlock_unlock(&domain->event_lock);
			return error;
		}
	}
	if(!domain->callback_active)domain->callback_owner=0;
	spinlock_unlock(&domain->event_lock);
	return 0;
}

static efi_status prepare_exit(efi_execution*image,const cpu_context_aarch64*cpu){
	mutex_lock_uninterruptible(&image->domain->lock);
	bool runtime_driver=false;
	for(list*l=list_first(image->domain->loaded_images);l;l=list_next(l)){
		container_val(record,l,efi_image_record,node);
		if(record->subsystem==SUBSYS_EFI_RT_DXE)runtime_driver=true;
	}
	bool available=__atomic_load_n(&image->domain->runtime_phase,__ATOMIC_ACQUIRE)==EFI_DOMAIN_BOOT_SERVICES;
	mutex_unlock(&image->domain->lock);
	if(!available)return EFI_NOT_READY;
	if(image->domain->handoff==EFI_HANDOFF_VM)return efi_vm_exit_prepare(image,cpu);
	/* Runtime PE relocation snapshots must be available before retiring the
	 * loader which applied their physical relocations. */
	if(runtime_driver)return EFI_UNSUPPORTED;
	efi_status status=efi_execution_retained_prepare_for_exit(image->domain);
	if(status!=EFI_SUCCESS)return status;
	/* Created now so the Runtime snapshot carries it; filled in after the devices stop. */
	efi_status results=efi_handoff_results_reserve(image->domain);
	if(results!=EFI_SUCCESS)log_warn("handoff results variable not created: %#llx",(unsigned long long)results);
	efi_boot_exit*exit=zalloc(sizeof(*exit));
	if(!exit)return EFI_OUT_OF_RESOURCES;
	exit->image=image;
	exit->started=timer_read_milliseconds();
	int capture=efi_boot_exit_continuation(image,cpu,&exit->target);
	if(!capture)capture=efi_arm64_cpu_capture(image,&exit->target,&exit->mmu,NULL);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_CAPTURE_CONTEXT,capture?EFI_UNSUPPORTED:EFI_SUCCESS,capture,cpu->x1);
	if(capture){
		free(exit);
		return EFI_UNSUPPORTED;
	}
	exit->plan=kexec_plan_create(&exit->target);
	image->boot_exit=exit;
	if(!exit->plan)status=EFI_OUT_OF_RESOURCES;
	else status=efi_execution_retained_hold(image->domain,exit->plan,&exit->runtime);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_HOLD_RUNTIME,status,0,cpu->x1);
	if(status==EFI_SUCCESS){
		int error=efi_arm64_cpu_hold(image->domain,exit->plan);
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_HOLD_TRANSLATION,error?EFI_UNSUPPORTED:EFI_SUCCESS,error,cpu->x1);
		if(error)status=error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_UNSUPPORTED;
		else exit->architecture_held=true;
	}
	if(status==EFI_SUCCESS&&exit->runtime->runtime->state->reset==EFI_RETAINED_RESET_UNAVAILABLE)status=EFI_UNSUPPORTED;
	if(status==EFI_SUCCESS){
		mutex_lock_uninterruptible(&image->domain->lock);
		exit->arena_generation=exit->runtime->arena_generation;
		mutex_unlock(&image->domain->lock);
	}
	if(status==EFI_SUCCESS){
		int error=kexec_plan_prepare(exit->plan,&efi_boot_exit_backend,exit);
		if(error==EBUSY||error==ETIMEDOUT)status=EFI_NOT_READY;
		else if(error)status=error==ENOMEM?EFI_OUT_OF_RESOURCES:EFI_UNSUPPORTED;
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_PREPARE_MACHINE,status,error,cpu->x1);
	}
	if(status==EFI_SUCCESS){
		mutex_lock_uninterruptible(&image->domain->lock);
		exit->memory_generation=image->domain->memory_generation;
		mutex_unlock(&image->domain->lock);
	}
	if(status==EFI_SUCCESS){
		/* Prevent another actor from entering a new notification between the
		 * last running callback's completion and the machine freeze. */
		spinlock_lock(&image->domain->event_lock);
		image->domain->boot_exit_owner=(uintn_t)image;
		spinlock_unlock(&image->domain->event_lock);
		int error=drain_callbacks(image);
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_DRAIN_CALLBACKS,
			error?EFI_NOT_READY:EFI_SUCCESS,error,cpu->x1);
		if(!error)error=sched_handoff_begin(exit->scheduler,1000);
		if(!error)error=sched_handoff_freeze(exit->scheduler,1000);
		efi_service_trace_handoff_scheduler(image,exit->scheduler,error?EFI_NOT_READY:EFI_SUCCESS,error,cpu->x1);
		if(error)status=EFI_NOT_READY;
		else exit->tasks_frozen=true;
	}
	if(status!=EFI_SUCCESS)efi_boot_exit_release(image);
	return status;
}

bool efi_service_boot_exit(efi_execution*image,task*owner,cpu_context*context){
	cpu_context_aarch64*cpu=&context->arm64;
	efi_status status=EFI_INVALID_PARAMETER;
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_ENTER,EFI_SUCCESS,0,cpu->x1);
	if(
		!image||!owner||image->tpl!=TPL_APPLICATION||
		!arm64_emulated_exception_only(&image->arm64_cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL)||
		!image->arm64_cpu.registers[ARM64_EMULATED_SPSEL]
	){
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_VALIDATE_CALL,EFI_UNSUPPORTED,EPERM,cpu->x1);
		cpu->x0=EFI_UNSUPPORTED;
		return true;
	}
	if(!image->handoff_authorized||!task_capable(owner,NS_CAP_SYS_BOOT)){
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_VALIDATE_CALL,EFI_ACCESS_DENIED,EPERM,cpu->x1);
		cpu->x0=EFI_ACCESS_DENIED;
		return true;
	}
	efi_image_record*record=efi_image_find_get(image->domain,cpu->x0);
	bool valid=record!=NULL;
	efi_image_unref(record);
	if(!valid||!cpu->x1)goto done;
#if defined(__aarch64__)
	/* The service stub returns to the loader's own caller through x30. */
	if(!image->nt_errata){
		char value[8];
		bool disabled=cmdline_get_value(value,sizeof(value),"efi_nt_errata")&&
			!strcmp(value,"0");
		if(disabled){
			static bool reported;
			image->nt_errata=true;
			if(!__atomic_exchange_n(&reported,true,__ATOMIC_RELAXED))
				log_info("EFI Runtime: NT kernel errata patch disabled by efi_nt_errata=0");
		}else efi_nt_errata_patch(image,cpu->x30);
	}
#endif
	if(image->boot_exit){
		mutex_lock_uninterruptible(&image->domain->lock);
		bool changed=image->boot_exit->arena_generation!=image->domain->arena_generation||
			image->boot_exit->memory_generation!=image->domain->memory_generation;
		mutex_unlock(&image->domain->lock);
		if(changed){
			efi_boot_exit_release(image);
			goto done;
		}
	}
	if(!image->boot_exit){
		mutex_lock_uninterruptible(&image->domain->lock);
		bool issued=cpu->x1==image->domain->last_memory_map_key;
		mutex_unlock(&image->domain->lock);
		if(!issued)goto done;
		status=prepare_exit(image,cpu);
		/* Preparation changes the real physical map. The caller must obtain
		 * a fresh map; all prepared resources are reused on the retry. */
		if(status==EFI_SUCCESS)status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(!efi_domain_map_key_current(image->domain,cpu->x1))goto done;
	efi_boot_exit*exit=image->boot_exit;
	if(!exit->vm&&kexec_plan_get_state(exit->plan)!=KEXEC_PLAN_READY){
		efi_boot_exit_release(image);
		goto done;
	}
	if(efi_boot_exit_continuation(image,cpu,&exit->target)||
		!efi_boot_exit_runtime_level_supported(exit->target.level))goto fail;
	if(efi_arm64_cpu_capture(image,&exit->target,&exit->mmu,NULL))goto fail;
	if(!exit->vm&&kexec_plan_update_target(exit->plan,&exit->target))goto fail;
	exit->key=cpu->x1;
	efi_boot_exit_signal_notifications(image->domain);
	image->continuation=(efi_event_continuation){.type=EFI_EVENT_CONTINUE_BOOT_EXIT};
	status=EFI_SUCCESS;
	goto done;
fail:
	efi_boot_exit_release(image);
done:
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_REQUEST_MAP,status,0,cpu->x1);
	cpu->x0=status;
	return true;
}

bool efi_service_boot_exit_continue(efi_execution*image,efi_status*status){
	efi_boot_exit*exit=image->boot_exit;
	if(!exit){
		*status=EFI_INVALID_PARAMETER;
		return true;
	}
	if(exit->vm)return efi_vm_exit_continue(image,status);
	bool pending=false;
	spinlock_lock(&image->domain->event_lock);
	for(list*l=list_first(image->domain->events);l;l=list_next(l)){
		container_val(event,l,efi_domain_event,node);
		if(event->grouped&&(
			!memcmp(&event->group,&gEfiEventBeforeExitBootServicesGuid,sizeof(event->group))||
			!memcmp(&event->group,&gEfiEventExitBootServicesGuid,sizeof(event->group)))&&
			(event->queued||event->running)){
			pending=true;
			break;
		}
	}
	spinlock_unlock(&image->domain->event_lock);
	if(pending)return false;
	mutex_lock_uninterruptible(&image->domain->lock);
	bool changed=exit->arena_generation!=image->domain->arena_generation||
		exit->memory_generation!=image->domain->memory_generation;
	mutex_unlock(&image->domain->lock);
	if(changed){
		efi_boot_exit_release(image);
		*status=EFI_INVALID_PARAMETER;
		return true;
	}
	spinlock_lock(&image->domain->event_lock);
	bool exit_notifications_sent=image->domain->boot_exit_exit_notifications_sent;
	spinlock_unlock(&image->domain->event_lock);
	if(!exit_notifications_sent){
		if(!efi_domain_runtime_phase_enter(image->domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING)){
			efi_boot_exit_release(image);
			*status=EFI_ABORTED;
			return true;
		}
		efi_boot_exit_signal_exit_notifications(image->domain);
		return false;
	}
	/* The OS starts on this translation: no firmware-time memory type stays. */
	efi_domain_reset_memory_cache(image->domain);
	int finalized=efi_arm64_cpu_finalize(image->domain);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_FINAL_TRANSLATION,finalized?EFI_INVALID_PARAMETER:EFI_SUCCESS,finalized,exit->key);
	if(finalized){
		efi_boot_exit_release(image);
		*status=EFI_INVALID_PARAMETER;
		return true;
	}
	int capture=efi_arm64_cpu_capture(image,&exit->target,&exit->mmu,kexec_arm64_memory(exit->architecture));
	if(!capture){
		/* The old native vectors belong to the host and die at commit. Keep the
		 * continuation window inside the retained Runtime code instead, but
		 * preserve a vector base the loader explicitly supplied. */
		uint64_t native_vectors=image->el1&&image->el1->native?
			efi_native_default_vectors(image->domain):0;
		if(!exit->mmu.vbar||(
			native_vectors&&exit->mmu.vbar==native_vectors
		))exit->mmu.vbar=efi_execution_retained_vectors(exit->runtime);
		if(!exit->mmu.vbar)capture=EFAULT;
		else log_debug("EFI Runtime: retained %s vectors=0x%llx state=0x%llx",
			exit->target.level==KEXEC_LEVEL_EL2?"EL2":"EL1",
			(unsigned long long)exit->mmu.vbar,
			(unsigned long long)mm_pinned_phys(exit->runtime->runtime->data));
		if(!capture)capture=kexec_plan_update_target(exit->plan,&exit->target);
	}
	if(!capture)capture=efi_arm64_cpu_apply_handoff(image,exit->architecture,&exit->mmu);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_VALIDATE_CONTEXT,capture?EFI_UNSUPPORTED:EFI_SUCCESS,capture,exit->key);
	if(capture){
		efi_boot_exit_release(image);
		*status=EFI_UNSUPPORTED;
		return true;
	}
	if(!efi_domain_map_key_current(image->domain,exit->key)){
		efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_FINAL_MAP,EFI_INVALID_PARAMETER,ESTALE,exit->key);
		efi_boot_exit_release(image);
		*status=EFI_INVALID_PARAMETER;
		return true;
	}
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	efi_acpi_test_observe_ebs(image->domain, exit->key);
#endif
	/* Provider workers are already frozen and return if this exit is rolled back:
	 * only the handoff operations may touch them, a teardown would wait for ever. */
	int error=kexec_plan_quiesce(exit->plan);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_QUIESCE,error?EFI_DEVICE_ERROR:EFI_SUCCESS,error,exit->key);
	if(error){
		efi_boot_exit_release(image);
		*status=error==ESTALE?EFI_INVALID_PARAMETER:EFI_DEVICE_ERROR;
		return true;
	}
	efi_variables_mark_read_only(image->domain);
	efi_service_trace_handoff(image,EFI_HANDOFF_TRACE_COMMIT,EFI_SUCCESS,0,exit->key);
	kexec_plan_commit(exit->plan);
}
