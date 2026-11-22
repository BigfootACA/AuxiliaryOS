/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DT_FIXUP_RESERVATIONS_H
#define KERNEL_UEFI_DT_FIXUP_RESERVATIONS_H

#include"../../domain/memory-reservations.h"
#include<kernel/firmware/efi-rt.h>

typedef struct dt_reservations{
	efi_memory_reservation*ranges;
	size_t count;
}dt_reservations;

extern efi_status dt_fixup_collect(const void*tree,dt_reservations*reservations);
extern efi_status dt_fixup_memory(void*tree,void*host,const efi_boot_mem_map*map);

#endif
