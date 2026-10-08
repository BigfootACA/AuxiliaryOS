/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_INVENTORY_H
#define KERNEL_MM_INVENTORY_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef enum mm_physical_use{
	MM_PHYSICAL_UNMANAGED,
	MM_PHYSICAL_FREE,
	MM_PHYSICAL_KERNEL,
	MM_PHYSICAL_USER_DATA,
	MM_PHYSICAL_USER_CODE,
	MM_PHYSICAL_KERNEL_CODE,
	MM_PHYSICAL_USER_DATA_KERNEL_CODE,
}mm_physical_use;
struct memory_map;

/* Writers may nest; a snapshot is valid only while no writer overlaps it. */
extern void mm_inventory_write_begin(void);
extern void mm_inventory_write_end(void);
extern uint64_t mm_inventory_version(void);
extern bool mm_inventory_snapshot_valid(uint64_t version);
extern bool mm_inventory_read_begin(uint64_t*version);
extern void mm_inventory_user_mapping(uintn_t physical,size_t size,bool executable,bool add);
extern void mm_inventory_privileged_mapping(uintn_t physical,size_t size,bool add);
extern void mm_inventory_page_uses(uintn_t physical,mm_physical_use*uses,size_t count);
extern int mm_inventory_copy_map(struct memory_map*map,size_t capacity,size_t*count);
extern bool mm_inventory_kernel_executable(uintn_t physical);

#endif
