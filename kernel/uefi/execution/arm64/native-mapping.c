/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"

int efi_arm64_native_clear_locked(efi_arm64_cpu_state*state){
	if(!state->native_mm)return 0;
	int error=mm_unmap_area(state->native_mm,VIRT_USER_START,VIRT_USER_END-VIRT_USER_START);
	int upper=efi_arm64_upper_clear_locked(state);
	if(!error)error=upper;
	if(error)state->native_error=error;
	return error;
}

int efi_arm64_native_invalidate_locked(efi_arm64_cpu_state*state){
	if(!state->native_mm)return 0;
	int error=mm_invalidate_pinned_cache(state->native_mm);
	int upper=efi_arm64_upper_invalidate_locked(state);
	if(!error)error=upper;
	if(error)state->native_error=error;
	return error;
}

static int cache_page(efi_arm64_cpu_state*state,uintn_t virtual,uintn_t physical,uint32_t permissions){
	if(virtual>=VIRT_USER_END)return efi_arm64_upper_map_locked(state,virtual,physical,permissions);
	if(virtual<VIRT_USER_START||virtual>=VIRT_USER_END||virtual%PAGE_SIZE||physical%PAGE_SIZE)return EFAULT;
	size_t offset=0;
	uint32_t source_prot=0;
	/* Patched code executes from its shadow in every translation regime. */
	mm_pinned_region*pin=efi_arm64_patch_shadow(state,physical);
	if(pin)permissions&=~VM_WRITE;
	else{
		pin=efi_arm64_physical_pin(state,physical,&offset,&source_prot);
		if(!pin)return EFAULT;
		permissions&=source_prot;
	}
	int error=mm_map_pinned_cached_page(state->native_mm,virtual,pin,offset,permissions);
	mm_pinned_unref(pin);
	return error;
}

int efi_arm64_native_map_locked(
	efi_arm64_cpu_state*state,uint64_t address,arm64_stage1_access access,arm64_stage1_translation*fault
){
	if(state->native_error)return state->native_error;
	if(address<VIRT_USER_START)return EFAULT;
	if(address>=VIRT_USER_END&&!arm64_mmu_upper_address(round_down(address,PAGE_SIZE),PAGE_SIZE))return ENOTSUP;
	uintn_t page=round_down((uintn_t)address,PAGE_SIZE);
	const arm64_stage1_context context={.level=efi_arm64_translation_level(state)};
	arm64_stage1_translation translation={0};
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	int error=arm64_stage1_translate(
		&state->translation,&operations,state,page,PAGE_SIZE,access,&context,&translation
	);
	if(fault)*fault=translation;
	if(error)return error;
	/* A host EL0 leaf implements the authorized EL1 guest view. Its AP/XN
	 * permissions are intersected with immutable physical ownership. */
	return cache_page(state,page,(uintn_t)translation.physical,(uint32_t)translation.permissions);
}

int efi_arm64_native_seed_locked(efi_arm64_cpu_state*state,const cpu_context_aarch64*frame){
	if(!frame||state->native_active)return 0;
	/* TTBR writes do not evict already cached instructions or the active
	 * stack. Keep these two real old-regime translations until guest TLBI. */
	int error=efi_arm64_native_map_locked(state,frame->elr,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,NULL);
	if(error&&error!=EEXIST)return error;
	error=efi_arm64_native_map_locked(state,frame->sp-1,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE,NULL);
	return error==EEXIST?0:error;
}
