/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_WATCHDOG_H
#define KERNEL_UEFI_DOMAIN_WATCHDOG_H

#include<kernel/firmware/efi-domain.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define EFI_WATCHDOG_DATA_LIMIT (64U*1024U)

typedef struct efi_watchdog_info{
	/* CLOCK_MONOTONIC deadline in100 ns units. */
	uint64_t deadline;
	uint64_t code;
	uint64_t generation;
	size_t data_size;
	bool armed;
	bool firing;
	bool worker_present;
}efi_watchdog_info;

extern efi_status efi_watchdog_set(efi_domain*domain,uint64_t timeout,uint64_t code,const void*data,size_t size);
/* Optional data receives the immutable diagnostic snapshot. Info-only reads
 * require no output data buffer. The caller holds no domain locks. */
extern efi_status efi_watchdog_query(efi_domain*domain,efi_watchdog_info*info,void*data,size_t capacity);

#endif
