/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_INVENTORY_H
#define KERNEL_MM_INVENTORY_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/initdata.h>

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

/*
 * MEM_HEAP/MEM_KERNEL registration prepares every metadata consumer before
 * publishing RAM. Preparers may sleep and inspect the current physical map.
 * Callers must not hold page, map, kernel-mapping or other spinlocks, nor run
 * in IRQ context. Preparers must not change the physical map or recursively
 * register RAM. They must be idempotent and may retain reserved capacity when
 * another preparer refuses a registration; refused RAM is never published.
 */
typedef int(*mm_map_reserver)(const struct memory_map*incoming);
#define REGISTER_MM_MAP_RESERVER(_name,_callback) INITDATA(mm_map_reserver_##_name,INITDATA_MM_MAP_RESERVER,_callback)
/*
 * Serialize initial consumer activation with RAM registration. Only this
 * preparer receives NULL, meaning initial reservation/activation; it is not
 * broadcast to other consumers. The same sleepable/no-recursion contract
 * applies. Subsequent RAM preflights receive the original non-NULL argument.
 */
extern int mm_map_reservation_prepare(mm_map_reserver reserver);

/* Enable once after early boot, before any concurrent writer or reader. */
extern void mm_inventory_init(void);

/* Writers may nest; a snapshot is valid only while no writer overlaps it. */
/* Updates protect intermediate mapping state without declaring a physical
 * change. Classification writers and actual allocation/free still advance
 * the version, including changes which later restore the original map. */
extern void mm_inventory_update_begin(void);
extern void mm_inventory_update_end(void);
extern void mm_inventory_write_begin(void);
extern void mm_inventory_write_end(void);
extern uint64_t mm_inventory_version(void);
extern bool mm_inventory_snapshot_valid(uint64_t version);
extern bool mm_inventory_read_begin(uint64_t*version);
extern void mm_inventory_user_mapping(uintn_t physical,size_t size,bool executable,bool add);
/* The same for count single pages, each at an address of its own. */
extern void mm_inventory_user_pages(const uintn_t*physical,size_t count,bool executable,bool add);
extern void mm_inventory_privileged_mapping(uintn_t physical,size_t size,bool add);
extern void mm_inventory_page_uses(uintn_t physical,mm_physical_use*uses,size_t count);
extern int mm_inventory_copy_map(struct memory_map*map,size_t capacity,size_t*count);
extern bool mm_inventory_kernel_executable(uintn_t physical);
/* Describes the direct-map leaf containing physical. Returns a page-aligned
 * consecutive extent with uniform execution permission, bounded by size. */
extern size_t mm_inventory_kernel_execute_span(uintn_t physical,size_t size,bool*executable);

#endif
