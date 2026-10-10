/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-private.h"

efi_status efi_provider_capture_arguments(
	mm_struct*mm,unsigned count,const uint64_t*registers,uintn_t stack,uint64_t*arguments
){
	uint64_t captured[EFI_PROVIDER_ARGUMENTS_MAX]={0};
	if(!mm||!registers||!arguments||!count||count>EFI_PROVIDER_ARGUMENTS_MAX)return EFI_INVALID_PARAMETER;
	unsigned register_count=MIN(count,EFI_PROVIDER_REGISTER_ARGUMENTS);
	memcpy(captured,registers,register_count*sizeof(*captured));
	if(count>EFI_PROVIDER_REGISTER_ARGUMENTS){
		size_t bytes=(count-EFI_PROVIDER_REGISTER_ARGUMENTS)*sizeof(*captured);
		if(stack%EFI_PROVIDER_STACK_ALIGNMENT||!efi_provider_user_range(mm,stack,bytes,VM_READ))return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(mm,captured+EFI_PROVIDER_REGISTER_ARGUMENTS,stack,bytes))return EFI_INVALID_PARAMETER;
	}
	/* Publish a complete snapshot only after all guest reads have succeeded. */
	memcpy(arguments,captured,sizeof(captured));
	return EFI_SUCCESS;
}
