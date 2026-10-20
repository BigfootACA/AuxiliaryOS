/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DELAY_DEADLINE_H
#define KERNEL_UEFI_DELAY_DEADLINE_H

#include<stdint.h>
#include<stdbool.h>

#define EFI_DELAY_UNITS_PER_SECOND UINT64_C(10000000)
#define EFI_DELAY_UNITS_PER_US UINT64_C(10)
#define EFI_DELAY_UNITS_PER_MS UINT64_C(10000)
#define EFI_METRONOME_TICK_PERIOD 1000U

static inline bool efi_delay_deadline(uint64_t now,uint64_t us,uint64_t frequency,uint64_t*deadline){
	if(!deadline)return false;
	if(!us){
		*deadline=now;
		return true;
	}
	if(!frequency)return false;
	uint64_t quantum=EFI_DELAY_UNITS_PER_SECOND/frequency+!!(EFI_DELAY_UNITS_PER_SECOND%frequency)+1;
	if(quantum>UINT64_MAX-now||us>(UINT64_MAX-now-quantum)/EFI_DELAY_UNITS_PER_US)return false;
	*deadline=now+us*EFI_DELAY_UNITS_PER_US+quantum;
	return true;
}

static inline bool efi_metronome_deadline(uint64_t now,uint32_t ticks,uint64_t*deadline){
	if(!deadline)return false;
	if(!ticks){
		*deadline=now;
		return true;
	}
	uint64_t base=now-now%EFI_METRONOME_TICK_PERIOD;
	uint64_t span=(uint64_t)ticks*EFI_METRONOME_TICK_PERIOD;
	if(span>UINT64_MAX-base)return false;
	*deadline=base+span;
	return true;
}

#endif
