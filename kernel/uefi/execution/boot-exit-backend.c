/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-exit-private.h"
#include"retained-binding-private.h"
#include<kernel/core/driver.h>
#include<kernel/mm/inventory.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"arm64/cpu-state.h"
#include"service-trace.h"
#include"handoff-results.h"

static void boot_disk_add(efi_boot_exit*exit,const efi_image_record*record){
	uint64_t id=0;
	if(!record||!record->device||efi_provider_handle_disk(exit->image->domain,record->device,&id)!=EFI_SUCCESS)return;
	gendisk*disk=blk_disk_get_by_id(id),*whole=disk;
	while(whole&&whole->parent)whole=whole->parent;
	for(size_t i=0;whole&&whole->controller&&i<ARRAY_SIZE(exit->boot_disks);i++){
		if(exit->boot_disks[i]==disk)break;
		if(exit->boot_disks[i])continue;
		exit->boot_disks[i]=disk;
		__atomic_store_n(&whole->controller->dma_handoff_boot,true,__ATOMIC_RELEASE);
		log_debug("EFI handoff: %s boots from %s",whole->controller->id,disk->name);
		return;
	}
	blk_disk_put(disk);
}

/* The next OS reads the disks its loaders came from: their controllers keep
 * reaching memory after the handoff. Needs the providers still callable. */
static void boot_disks_mark(efi_boot_exit*exit){
	const efi_execution*image=exit->image;
	boot_disk_add(exit,image->root);
	boot_disk_add(exit,image->current);
	for(unsigned i=0;i<image->call_depth;i++)
		if(image->calls[i].type==EFI_IMAGE_CALL_START)boot_disk_add(exit,image->calls[i].target);
}

static void boot_disks_release(efi_boot_exit*exit){
	for(size_t i=0;i<ARRAY_SIZE(exit->boot_disks);i++){
		gendisk*disk=exit->boot_disks[i],*whole=disk;
		if(!disk)continue;
		while(whole->parent)whole=whole->parent;
		__atomic_store_n(&whole->controller->dma_handoff_boot,false,__ATOMIC_RELEASE);
		blk_disk_put(disk);
		exit->boot_disks[i]=NULL;
	}
}

static int prepare(kexec_plan*plan,void*context){
	efi_boot_exit*exit=context;
	boot_disks_mark(exit);
	exit->scheduler=sched_handoff_prepare();
	if(!exit->scheduler)return errno?:ENOMEM;
	exit->cpus=cpu_shutdown_prepare();
	if(!exit->cpus)return errno?:ENOTSUP;
	int error=cpu_shutdown_arm(exit->cpus,exit->scheduler);
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_PREPARE_CPUS,
		error?EFI_DEVICE_ERROR:EFI_SUCCESS,error,exit->key);
	if(error)return error;
	if((error=efi_providers_handoff_prepare(exit->image->domain,&exit->providers))){
		efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_PREPARE_PROVIDERS,
			EFI_DEVICE_ERROR,error,exit->key);
		return error;
	}
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_PREPARE_PROVIDERS,
		EFI_SUCCESS,0,exit->key);
	/* Offline devices remove their children, which a captured plan forbids. */
	if((error=device_handoff_take_offline()))return error;
	exit->devices_offline=true;
	/* Probes may still need to start workers. Let them finish before the
	 * scheduler reservation closes task publication and freezes the machine. */
	exit->devices=device_handoff_prepare_timeout(1000);
	if(!exit->devices){
		error=errno?:ENOTSUP;
		efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_PREPARE_DEVICES,
			EFI_DEVICE_ERROR,error,exit->key);
		return error;
	}
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_PREPARE_DEVICES,
		EFI_SUCCESS,0,exit->key);
	if((error=irq_retirement_capture(&exit->interrupts))){
		efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_CAPTURE_INTERRUPTS,
			EFI_DEVICE_ERROR,error,exit->key);
		return error;
	}
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_CAPTURE_INTERRUPTS,
		EFI_SUCCESS,0,exit->key);
	if((error=kexec_arm64_prepare(plan,&exit->architecture)))return error;
	mm_pinned_region*psci=kexec_arm64_psci_memory(exit->architecture);
	if(psci&&efi_domain_adopt_region(exit->image->domain,psci,efi_reserved_memory_type,
		VM_READ|VM_EXEC,&exit->psci)!=EFI_SUCCESS)return ENOMEM;
	efi_status status=efi_domain_adopt_region(
		exit->image->domain,kexec_arm64_memory(exit->architecture),efi_bs_code,VM_READ|VM_EXEC,&exit->bridge
	);
	return status==EFI_SUCCESS?0:ENOMEM;
}

static int quiesce(kexec_plan*plan,void*context){
	efi_boot_exit*exit=context;
	int error=0;
	if(!exit->tasks_frozen){
		if((error=sched_handoff_begin(exit->scheduler,1000)))return error;
		if((error=sched_handoff_freeze(exit->scheduler,1000)))return error;
		exit->tasks_frozen=true;
	}
	error=efi_providers_handoff_drain_timeout(exit->providers,EFI_PROVIDER_HANDOFF_TIMEOUT_MS);
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_DRAIN_PROVIDERS,
		error?EFI_DEVICE_ERROR:EFI_SUCCESS,error,exit->key);
	if(!error)error=device_handoff_drain_timeout(exit->devices,EFI_PROVIDER_HANDOFF_TIMEOUT_MS);
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_DRAIN_DEVICES,error?EFI_DEVICE_ERROR:EFI_SUCCESS,error,exit->key);
	if(error)return error;
	efi_domain*domain=exit->image->domain;
	if(!efi_domain_map_key_current(domain,exit->key))return ESTALE;
	uintn_t key;
	efi_status status=efi_execution_retained_arm(exit->runtime,kexec_plan_target(plan)->level,&key);
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_ARM_RUNTIME,status,0,exit->key);
	if(status!=EFI_SUCCESS)return EIO;
	if(key!=exit->key||!efi_domain_map_key_current(domain,exit->key))return ESTALE;
	const char*reason=NULL;
	if(!efi_boot_exit_verify_retained(exit,&reason)){
		log_warn("EFI handoff retained Runtime verification failed (%s): %s",
			exit->target.level==KEXEC_LEVEL_EL2?"EL2":"EL1",reason?reason:"unknown");
		return EFAULT;
	}
	return 0;
}

static void rollback(kexec_plan*plan,void*context){
	(void)plan;
	efi_boot_exit*exit=context;
	(void)device_handoff_cancel(exit->devices);
	int error=efi_providers_handoff_rollback(exit->providers);
	if(error)log_warn("EFI provider handoff rollback failed: %s",strerror(error));
	(void)sched_handoff_cancel(exit->scheduler);
	efi_execution_retained_cancel(exit->runtime);
}

static void release(kexec_plan*plan,void*context){
	(void)plan;
	efi_boot_exit*exit=context;
	irq_retirement_release(&exit->interrupts);
	if(exit->devices)(void)device_handoff_destroy(exit->devices);
	int error=efi_providers_handoff_release(exit->providers);
	if(error)log_warn("EFI provider handoff release failed: %s",strerror(error));
	exit->providers=NULL;
	if(exit->scheduler)(void)sched_handoff_cancel(exit->scheduler);
	if(exit->cpus)(void)cpu_shutdown_destroy(exit->cpus);
	if(exit->scheduler)(void)sched_handoff_destroy(exit->scheduler);
	if(exit->bridge)(void)efi_domain_release_region(exit->image->domain,exit->bridge);
	if(exit->psci)(void)efi_domain_release_region(exit->image->domain,exit->psci);
	exit->bridge=NULL;
	exit->psci=NULL;
	kexec_arm64_release(exit->architecture);
	exit->devices=NULL;
	exit->scheduler=NULL;
	exit->cpus=NULL;
	exit->architecture=NULL;
	if(exit->devices_offline)device_handoff_bring_online();
	exit->devices_offline=false;
	boot_disks_release(exit);
}

static void commit(kexec_plan*plan,void*context){
	(void)plan;
	efi_boot_exit*exit=context;
	PANIC_IF(
		!efi_domain_runtime_phase_enter(exit->image->domain,EFI_DOMAIN_EXITING,EFI_DOMAIN_RUNTIME),
		"EFI handoff entered RUNTIME from the wrong domain phase"
	);
	PANIC_IF(efi_providers_handoff_commit(exit->providers),"EFI handoff failed to commit retained device protocols");
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_COMMIT_PROVIDERS,
		EFI_SUCCESS,0,exit->key);
	if(exit->image->dma_handoff!=DEVICE_DMA_HANDOFF_DEFAULT)
		device_dma_handoff_set_mode(exit->image->dma_handoff);
	if(device_handoff_stop(exit->devices)){
		int error;
		const char*failed=device_handoff_stop_failure(exit->devices,&error);
		panic("EFI handoff failed to stop DMA producer %s: %d",failed?:"?",error);
	}
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_STOP_DMA,EFI_SUCCESS,0,exit->key);
	(void)efi_handoff_results_publish(exit->runtime->runtime);
	PANIC_IF(sched_handoff_commit(exit->scheduler),"EFI handoff scheduler commit failed");
	PANIC_IF(cpu_shutdown_execute(exit->cpus,1000),"EFI handoff could not confirm secondary CPU_OFF");
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_STOP_CPUS,EFI_SUCCESS,0,exit->key);
	log_info("EFI Runtime %llu handoff: stopped %zu DMA producers and %zu secondary CPUs",
		(unsigned long long)exit->image->domain->id,device_handoff_count(exit->devices),cpu_shutdown_count(exit->cpus));
	arm_disable_exceptions();
	PANIC_IF(irq_retirement_stop(&exit->interrupts),"EFI handoff interrupt retirement failed");
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_STOP_INTERRUPTS,
		EFI_SUCCESS,0,exit->key);
	PANIC_IF(!efi_execution_retained_activate(exit->runtime),"EFI handoff Runtime activation failed");
	efi_service_trace_handoff(exit->image,EFI_HANDOFF_TRACE_ACTIVATE_RUNTIME,
		EFI_SUCCESS,0,exit->key);
	/* Activation finalizes stub permissions. Only existing, already preserved
	 * table pages may change here; the firmware view must match the final RS. */
	PANIC_IF(efi_arm64_cpu_finalize(exit->image->domain),"EFI handoff firmware translation finalization failed");
	log_info("EFI Runtime %llu handoff: runtime services activated, ExitBootServices took %llums",
		(unsigned long long)exit->image->domain->id,(unsigned long long)(timer_read_milliseconds()-exit->started));
	kexec_arm64_enter(exit->architecture);
}

const kexec_backend_ops efi_boot_exit_backend={
	.name="efi-arm64-physical-continuation",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_EL2|KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|
		KEXEC_BACKEND_STOP_TASKS|KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF|KEXEC_BACKEND_ARM64_MMU,
	.prepare=prepare,
	.quiesce=quiesce,
	.rollback=rollback,
	.release=release,
	.commit=commit,
};
