/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"virtual.h"
#include<kernel/virt/engine.h>
#include<kernel/soc/cpu.h>
#include<errno.h>
#if defined(__aarch64__)
#include<arch/arm64/native-virt.h>
#endif

int efi_execution_select_level(efi_execution_level requested,efi_execution_level*selected,virt_engine_kind*engine){
	if(!selected||!engine)return EINVAL;
	if(requested!=EFI_EXECUTION_AUTO&&requested!=EFI_EXECUTION_EL0&&requested!=EFI_EXECUTION_EL1&&
		requested!=EFI_EXECUTION_NATIVE)return EINVAL;
	*selected=EFI_EXECUTION_EL0;
	*engine=VIRT_ENGINE_AUTO;
	if(requested==EFI_EXECUTION_EL0)return 0;
#if defined(__aarch64__)
	if(requested==EFI_EXECUTION_NATIVE){
		/* Firmware holds CPU0 while it masks interrupts; another CPU keeps
		 * the kernel running meanwhile. */
		cpu*other=cpus_virt_map[1];
		if(!other||other->status!=CPU_RUNNING)return ENOTSUP;
		*selected=EFI_EXECUTION_NATIVE;
		return 0;
	}
#else
	if(requested==EFI_EXECUTION_NATIVE)return ENOTSUP;
#endif
#if defined(__aarch64__)
	virt_engine_info info;
	unsigned required=VIRT_ENGINE_BOUNDED_RUN|VIRT_ENGINE_SHARED_TRANSLATION|VIRT_ENGINE_REPLACE_MEMORY|
		VIRT_ENGINE_INVALIDATE_MEMORY|VIRT_ENGINE_FP_STATE|VIRT_ENGINE_HVC_EXIT;
	if(!virt_engine_query(VIRT_ENGINE_AUTO,&info)&&info.architecture==VIRT_ARCH_ARM64&&
		(info.features&required)==required&&(info.capabilities&VIRT_CAP_STATE)&&
		info.state_size==sizeof(arm64_native_state)&&info.run_model==VIRT_RUN_BOUNDED&&info.max_budget_us){
		*selected=EFI_EXECUTION_EL1;
		*engine=info.kind;
		return 0;
	}
#endif
	return requested==EFI_EXECUTION_EL1?ENOTSUP:0;
}

int efi_execution_select_handoff(
	efi_execution_level requested,efi_handoff_mode handoff,efi_execution_level*selected,virt_engine_kind*engine
){
	if(handoff==EFI_HANDOFF_KEXEC)return efi_execution_select_level(requested,selected,engine);
	if(handoff!=EFI_HANDOFF_VM)return EINVAL;
	if(requested==EFI_EXECUTION_EL0||requested==EFI_EXECUTION_NATIVE)return ENOTSUP;
	int error=efi_execution_select_level(requested,selected,engine);
	if(error)return error;
	if(*selected!=EFI_EXECUTION_EL1)return ENOTSUP;
	virt_engine_info info;
	if((error=virt_engine_query(*engine,&info)))return error;
	if(info.kind!=VIRT_ENGINE_ARM64_NVHE&&info.kind!=VIRT_ENGINE_ARM64_VHE)return ENOTSUP;
	return info.features&VIRT_ENGINE_CPU_IRQ_LINES?0:ENOTSUP;
}

efi_status efi_domain_apply_translation(efi_domain*domain){
	switch(efi_domain_sync_translation(domain)){
		case 0:return EFI_SUCCESS;
		case ENOMEM:return EFI_OUT_OF_RESOURCES;
		case ECANCELED:return EFI_ABORTED;
		default:return EFI_DEVICE_ERROR;
	}
}

#if !defined(__aarch64__)
int efi_domain_map_device(efi_domain*domain,uint64_t base,uint64_t size){
	(void)domain,(void)base,(void)size;
	return ENOTSUP;
}

int efi_domain_unmap_device(efi_domain*domain,uint64_t base,uint64_t size){
	(void)domain,(void)base,(void)size;
	return ENOTSUP;
}

int efi_domain_sync_translation(efi_domain*domain){
	(void)domain;
	return 0;
}
#endif
