/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

efi_status efi_retained_reset(efi_retained_state*state,efi_reset_type type){
	if(!efi_retained_lock(state))return EFI_NOT_READY;
	uint64_t function=0,argument=0;
	efi_retained_reset_conduit conduit=state->reset;
	if(state->phase<EFI_RETAINED_PHYSICAL){
		efi_retained_unlock(state);
		return EFI_UNSUPPORTED;
	}
	switch(type){
		case RESET_COLD:function=state->cold_reset;break;
		case RESET_WARM:function=state->warm_reset;argument=state->warm_argument;break;
		case RESET_SHUTDOWN:function=state->power_off;break;
		case RESET_PLATFORM_SPECIFIC:
			efi_retained_unlock(state);
			return EFI_UNSUPPORTED;
		default:
			efi_retained_unlock(state);
			return EFI_INVALID_PARAMETER;
	}
	efi_retained_unlock(state);
	if(!function||(conduit!=EFI_RETAINED_RESET_HVC&&conduit!=EFI_RETAINED_RESET_SMC))return EFI_UNSUPPORTED;
	{
		register uint64_t x0 __asm__("x0")=function;
		register uint64_t x1 __asm__("x1")=argument;
		register uint64_t x2 __asm__("x2")=0;
		register uint64_t x3 __asm__("x3")=0;
		if(conduit==EFI_RETAINED_RESET_HVC)
			__asm__ __volatile__("hvc #0":"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3)::"x4","x5","x6","x7","memory");
		else __asm__ __volatile__("smc #0":"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3)::"x4","x5","x6","x7","memory");
	}
	/* ResetSystem does not return, including a returned firmware call. */
	for(;;)__asm__ __volatile__("wfe":::"memory");
}
