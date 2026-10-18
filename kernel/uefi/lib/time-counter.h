/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_TIME_COUNTER_H
#define KERNEL_UEFI_TIME_COUNTER_H

#include<stdint.h>
#include<stdbool.h>

typedef enum efi_clock_counter{
	EFI_CLOCK_VIRTUAL_COUNTER,
	EFI_CLOCK_PHYSICAL_COUNTER,
}efi_clock_counter;

/* The architectural system counter is at least56 bits wide. Its low56
 * bits provide the same wrap domain on every supported implementation. */
#define EFI_ARM64_COUNTER_MASK UINT64_C(0x00ffffffffffffff)

static inline bool efi_clock_counter_valid(efi_clock_counter source){
	return source==EFI_CLOCK_VIRTUAL_COUNTER||source==EFI_CLOCK_PHYSICAL_COUNTER;
}

static inline bool efi_clock_counter_read(efi_clock_counter source,uint64_t*value){
	if(!value)return false;
#if defined(__aarch64__)
	uint64_t counter;
	switch(source){
		case EFI_CLOCK_VIRTUAL_COUNTER:
			__asm__ __volatile__("isb\nmrs %0,cntvct_el0":"=r"(counter)::"memory");
			break;
		case EFI_CLOCK_PHYSICAL_COUNTER:
			__asm__ __volatile__("isb\nmrs %0,cntpct_el0":"=r"(counter)::"memory");
			break;
		default:return false;
	}
	*value=counter&EFI_ARM64_COUNTER_MASK;
	return true;
#else
	(void)source;
	return false;
#endif
}

static inline uint64_t efi_clock_counter_midpoint(uint64_t before,uint64_t after){
	return (before+(((after-before)&EFI_ARM64_COUNTER_MASK)/2))&EFI_ARM64_COUNTER_MASK;
}

#endif
