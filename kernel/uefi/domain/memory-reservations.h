/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_MEMORY_RESERVATIONS_H
#define KERNEL_UEFI_DOMAIN_MEMORY_RESERVATIONS_H

#include<kernel/firmware/efi-domain.h>

typedef struct efi_memory_reservation{
	uintn_t address;
	size_t pages;
	efi_memory_type type;
}efi_memory_reservation;

extern efi_status efi_domain_reserve_ranges(
	efi_domain*domain,const efi_memory_reservation*ranges,size_t count
);
extern efi_status efi_domain_reserve_ranges_locked(
	efi_domain*domain,const efi_memory_reservation*ranges,size_t count
);

#endif
