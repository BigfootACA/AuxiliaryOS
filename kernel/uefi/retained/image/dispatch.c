/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

efi_status efi_retained_dispatch(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t unused,efi_retained_method method,efi_retained_state*state
){
	(void)unused;
	if(!state||method>=EFI_RETAINED_METHOD_COUNT)return EFI_INVALID_PARAMETER;
	if(method==EFI_RETAINED_SET_VIRTUAL_MAP)return efi_retained_set_virtual_map(state,a0,a1,a2,(const void*)a3);
	if(method==EFI_RETAINED_RESET_SYSTEM)return efi_retained_reset(state,(efi_reset_type)a0);
	if(!efi_retained_lock(state))return EFI_NOT_READY;
	efi_status status=EFI_UNSUPPORTED;
	if (state->phase < EFI_RETAINED_PHYSICAL)
		goto done;
	/* Only ConvertPointer is legal while the virtual-address notification
	 * callbacks run.  Other CPUs must not observe or execute a half-converted
	 * service table. */
	if(state->phase==EFI_RETAINED_CONVERTING&&method!=EFI_RETAINED_CONVERT_POINTER){
		status=EFI_NOT_READY;
		goto done;
	}
	switch(method){
		case EFI_RETAINED_GET_TIME:status=efi_retained_get_time(state,(void*)a0,(void*)a1);break;
		case EFI_RETAINED_SET_TIME:status=efi_retained_set_time(state,(const void*)a0);break;
		case EFI_RETAINED_GET_WAKEUP_TIME:status=efi_retained_get_alarm(state,(void*)a0,(void*)a1,(void*)a2);break;
		case EFI_RETAINED_SET_WAKEUP_TIME:status=EFI_WRITE_PROTECTED;break;
		case EFI_RETAINED_CONVERT_POINTER:status=efi_retained_convert(state,a0,(void*)a1);break;
		case EFI_RETAINED_GET_VARIABLE:
			status=efi_retained_variable_get(state,(void*)a0,(void*)a1,(void*)a2,(void*)a3,(void*)a4);
			break;
		case EFI_RETAINED_NEXT_VARIABLE:status=efi_retained_variable_next(state,(void*)a0,(void*)a1,(void*)a2);break;
		case EFI_RETAINED_SET_VARIABLE:status=a0&&a1?EFI_WRITE_PROTECTED:EFI_INVALID_PARAMETER;break;
		case EFI_RETAINED_HIGH_MONOTONIC:
			if(!a0)status=EFI_INVALID_PARAMETER;
			else{
				*(uint32_t*)a0=++state->high_monotonic;
				status=EFI_SUCCESS;
			}
			break;
		case EFI_RETAINED_QUERY_VARIABLE:status=efi_retained_variable_query(state,a0,(void*)a1,(void*)a2,(void*)a3);break;
		case EFI_RETAINED_UPDATE_CAPSULE:case EFI_RETAINED_QUERY_CAPSULE:break;
		default:break;
	}
done:
	efi_retained_unlock(state);
	return status;
}
