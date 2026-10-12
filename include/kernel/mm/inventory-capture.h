/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_INVENTORY_CAPTURE_H
#define KERNEL_MM_INVENTORY_CAPTURE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/inventory.h>

typedef struct mm_inventory_capture_guard{
	uintn_t irq_flags;
	uint64_t version;
	size_t acquired;
	bool held;
}mm_inventory_capture_guard;

/* Register each permanent classification lock once. Writers retain their
 * normal locking; capture only tries locks, unwinding before any wait.
 * A successful guard masks local IRQs and holds every registered lock.
 * Capturing must not allocate, sleep, log or call an ordinary locking reader.
 * Release before formatting/copying output, whose callbacks may allocate. */
#define REGISTER_MM_INVENTORY_LOCK(_name,_lock) INITDATA(mm_inventory_lock_##_name,INITDATA_MM_INVENTORY_LOCK,_lock)
extern bool mm_inventory_capture_begin(mm_inventory_capture_guard*guard);
extern void mm_inventory_capture_end(mm_inventory_capture_guard*guard);
extern void mm_inventory_page_uses_locked(uintn_t physical,mm_physical_use*uses,size_t count);
extern int mm_inventory_copy_map_locked(struct memory_map*map,size_t capacity,size_t*count);
extern size_t mm_inventory_kernel_execute_span_locked(uintn_t physical,size_t size,bool*executable);

#endif
