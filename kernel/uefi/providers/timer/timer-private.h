/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_TIMER_PRIVATE_H
#define KERNEL_UEFI_TIMER_PRIVATE_H

#include"../provider-private.h"
#include"../../execution/execution-private.h"
#include"../../lib/delay-deadline.h"
#include<efi/protocols/timer_arch.h>

typedef enum efi_timer_method{
	EFI_TIMER_REGISTER_HANDLER,
	EFI_TIMER_SET_PERIOD,
	EFI_TIMER_GET_PERIOD,
	EFI_TIMER_SOFT_INTERRUPT,
	EFI_TIMER_METHOD_COUNT,
}efi_timer_method;

typedef struct efi_timer_state{
	efi_domain*domain;
	unsigned refs;
	uintn_t backing;
	uintn_t stubs;
	spinlock lock;
	wait_queue wait;
	efi_domain_event*source;
	/* EBS may unregister after the loader's final GetMemoryMap. */
	efi_domain_event*retired;
	uint64_t generation;
	uint64_t resolution;
	uint64_t period;
	uint64_t deadline;
	uint64_t delivered;
	uint64_t not_before;
	bool soft;
	bool paused;
	bool prepared;
	bool stop;
	bool worker_present;
	task*worker;
}efi_timer_state;

extern efi_timer_state*efi_timer_state_ref(efi_timer_state*state);
extern void efi_timer_state_put(efi_timer_state*state);
extern int efi_timer_worker_start(efi_timer_state*state);
extern void efi_timer_worker_stop(efi_timer_state*state);
extern efi_domain_event*efi_timer_source_pin_locked(efi_timer_state*state);
extern void efi_timer_unregister(efi_timer_state*state);
extern void efi_timer_release_retired(efi_timer_state*state);
extern efi_status efi_timer_register(efi_timer_state*state,efi_image_record*image,uintn_t function);
extern const struct efi_provider_handoff_ops efi_timer_handoff_ops;

#endif
