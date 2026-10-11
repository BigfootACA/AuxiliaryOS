/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-state.h"

/* This image cannot refer to a libc routine inside the discarded host. */
__attribute__((used,externally_visible)) void*memcpy(void*destination,const void*source,size_t bytes){
	uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<bytes;i++)out[i]=in[i];
	return destination;
}

__attribute__((used,externally_visible)) void*memset(void*destination,int value,size_t bytes){
	uint8_t*out=destination;
	for(size_t i=0;i<bytes;i++)out[i]=(uint8_t)value;
	return destination;
}

__attribute__((used,externally_visible)) int memcmp(const void*left,const void*right,size_t bytes){
	const uint8_t*a=left,*b=right;
	for(size_t i=0;i<bytes;i++)if(a[i]!=b[i])return a[i]-b[i];
	return 0;
}

void efi_retained_lock(efi_retained_state*state){
	while(__atomic_exchange_n(&state->lock,1,__ATOMIC_ACQUIRE))__asm__ __volatile__("yield":::"memory");
}

void efi_retained_unlock(efi_retained_state*state){
	__atomic_store_n(&state->lock,0,__ATOMIC_RELEASE);
}
