/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"virtual.h"
#include<kernel/virt/engine.h>
#include<kernel/soc/cpu.h>
#include<errno.h>

int efi_execution_select_level(efi_execution_level requested,efi_execution_level*selected){
	if(!selected)return EINVAL;
	if(requested!=EFI_EXECUTION_AUTO&&requested!=EFI_EXECUTION_EL0&&requested!=EFI_EXECUTION_EL1&&
		requested!=EFI_EXECUTION_NATIVE)return EINVAL;
	*selected=EFI_EXECUTION_EL0;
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
		VIRT_ENGINE_INVALIDATE_MEMORY|VIRT_ENGINE_FP_STATE;
	if(!virt_engine_query(VIRT_ENGINE_AUTO,&info)&&info.architecture==VIRT_ARCH_ARM64&&(info.features&required)==required){
		*selected=EFI_EXECUTION_EL1;
		return 0;
	}
#endif
	return requested==EFI_EXECUTION_EL1?ENOTSUP:0;
}
