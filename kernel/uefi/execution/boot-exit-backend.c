/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-exit-private.h"
#include"retained-binding-private.h"
#include<kernel/core/driver.h>
#include<kernel/mm/inventory.h>
#include<kernel/soc/iommu.h>
#include<kernel/storage/block-registry.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"arm64/cpu-state.h"
#include"service-trace.h"
#include"handoff-results.h"

/* Disks stacked on each other, far more than any real boot disk has. */
#define BOOT_DISK_DEPTH 8U

/* The device whose DMA goes through an IOMMU for this controller, itself or
 * one above it, as for a USB host under its glue. Only the devices of the
 * snapshot are pinned, so no other is dereferenced. */
static device*boot_dma_device(device**devices,size_t count,device*dev){
	for(;dev;dev=dev->parent){
		size_t i=0;
		while(i<count&&devices[i]!=dev)i++;
		if(i==count)return NULL;
		if(iommu_device_is_attached(dev))return dev;
	}
	return NULL;
}

/* Marks the device below each disk this one is stacked on, such as the UFS
 * under a virtual disk's file. False if a layer or a disk at the bottom has
 * none; the other layers are marked all the same. */
static bool boot_disk_mark_lowest(gendisk*disk,device**devices,size_t count,unsigned depth){
	while(disk->parent)disk=disk->parent;
	if(!depth)return false;
	if(disk->ops&&disk->ops->lower){
		bool found=true;
		int r;
		for(unsigned index=0;;index++){
			gendisk*lower=NULL;
			if((r=disk->ops->lower(disk,index,&lower))==ENOENT)return found&&index;
			if(r||!boot_disk_mark_lowest(lower,devices,count,depth-1U))found=false;
			blk_disk_put(lower);
		}
	}
	device*dma=boot_dma_device(devices,count,disk->controller);
	log_debug("EFI handoff: booted from %s, its DMA is %s",disk->name,dma?dma->id:"not behind a known IOMMU");
	if(!dma)return false;
	__atomic_store_n(&dma->dma_handoff_boot,true,__ATOMIC_RELEASE);
	return true;
}

static void boot_disk_mark(const efi_execution*image,const efi_image_record*record,device**devices,size_t count){
	uint64_t id=0;
	if(!record||!record->device||efi_provider_handle_disk(image->domain,record->device,&id)!=EFI_SUCCESS)return;
	gendisk*disk=blk_disk_get_by_id(id);
	/* Only an IOMMU a previous system used shuts out what is not marked. */
	if((!disk||!boot_disk_mark_lowest(disk,devices,count,BOOT_DISK_DEPTH))&&iommu_previous_system())
		log_warn("EFI handoff: no DMA device known for boot disk %s, the next OS may not reach it",
			disk?disk->name:"that is gone");
	blk_disk_put(disk);
}

/* The next OS reads the disks its loaders came from: their controllers keep
 * reaching memory after the handoff. Needs the providers still callable.
 * Without an image it only takes the marks back. */
static int boot_disks_mark(const efi_execution*image){
	size_t count;
	device**devices=device_bus_snapshot(&count);
	if(!devices){
		int error=errno;
		if(error&&!image)log_warn("EFI handoff: the boot disk's mark stays until the next handoff: %s",strerror(error));
		return error;
	}
	for(size_t i=0;i<count;i++)__atomic_store_n(&devices[i]->dma_handoff_boot,false,__ATOMIC_RELEASE);
	if(image){
		boot_disk_mark(image,image->root,devices,count);
		boot_disk_mark(image,image->current,devices,count);
		for(unsigned i=0;i<image->call_depth;i++)
			if(image->calls[i].type==EFI_IMAGE_CALL_START)
				boot_disk_mark(image,image->calls[i].target,devices,count);
	}
	device_bus_snapshot_put(devices,count);
	return 0;
}

static int prepare(kexec_plan*plan,void*context){
	efi_boot_exit*exit=context;
	int error=boot_disks_mark(exit->image);
	if(error)return error;
	exit->scheduler=sched_handoff_prepare();
	if(!exit->scheduler)return errno?:ENOMEM;
	exit->cpus=cpu_shutdown_prepare();
	if(!exit->cpus)return errno?:ENOTSUP;
	error=cpu_shutdown_arm(exit->cpus,exit->scheduler);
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
	/* A mark left here is taken back before the next handoff sets any. */
	(void)boot_disks_mark(NULL);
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
