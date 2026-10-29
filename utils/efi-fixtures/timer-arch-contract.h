/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_TIMER_ARCH_FIXTURE_CONTRACT_H
#define EFI_TIMER_ARCH_FIXTURE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/timer_arch.h>
#include<efi/protocols/loaded_image.h>

#define EFI_TIMER_CONTROL_GUID {0xf6e24aa9,0x36d1,0x4585,{0x99,0x03,0xd9,0x8d,0x44,0x61,0x04,0x87}}
#define EFI_TIMER_DRIVER_GUID {0xf6e24aaa,0x36d1,0x4585,{0x99,0x03,0xd9,0x8d,0x44,0x61,0x04,0x87}}
#define EFI_TIMER_IRQ_MASK UINT64_C(0x80)

typedef enum timer_probe_phase{
	TIMER_PROBE_ORDINARY,
	TIMER_PROBE_MASKED,
	TIMER_PROBE_NESTED,
	TIMER_PROBE_PIN_HOLD,
}timer_probe_phase;

typedef struct timer_fixture_control{
	volatile uint32_t count;
	volatile timer_probe_phase phase;
	volatile uint64_t elapsed;
	volatile uint64_t coalesced;
	volatile efi_status status;
	volatile efi_status unload_status;
	volatile uint32_t entered;
	volatile uint32_t release;
	volatile efi_status pin_status;
	efi_handle image;
}timer_fixture_control;

extern void*memcpy(void*destination,const void*source,size_t size);
extern void*memset(void*destination,int value,size_t size);

#endif
