/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

#if defined(__clang__)
#define EFI_RETAINED_USED __attribute__((used))
#else
#define EFI_RETAINED_USED __attribute__((used,externally_visible))
#endif

/* This image cannot refer to a libc routine inside the discarded host. */
EFI_RETAINED_USED void*memcpy(void*destination,const void*source,size_t bytes){
	uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<bytes;i++)out[i]=in[i];
	return destination;
}

EFI_RETAINED_USED void*memset(void*destination,int value,size_t bytes){
	uint8_t*out=destination;
	for(size_t i=0;i<bytes;i++)out[i]=(uint8_t)value;
	return destination;
}

EFI_RETAINED_USED int memcmp(const void*left,const void*right,size_t bytes){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<bytes;i++)if(a[i]!=b[i])return a[i]-b[i];
	return 0;
}

bool efi_retained_lock(efi_retained_state*state){
	if(!state)return false;
	for(;;){
		if(__atomic_load_n(&state->disabled,__ATOMIC_ACQUIRE))return false;
		if(!__atomic_exchange_n(&state->lock,1,__ATOMIC_ACQUIRE)){
			if(__atomic_load_n(&state->disabled,__ATOMIC_ACQUIRE)){
				__atomic_store_n(&state->lock,0,__ATOMIC_RELEASE);
				return false;
			}
			return true;
		}
		__asm__ __volatile__("yield":::"memory");
	}
}

void efi_retained_unlock(efi_retained_state*state){
	__atomic_store_n(&state->lock,0,__ATOMIC_RELEASE);
}
