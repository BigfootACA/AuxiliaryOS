/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_HOTPLUG_H
#define KERNEL_MM_HOTPLUG_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

typedef struct mm_page_hotplug mm_page_hotplug;

#if defined(HAVE_size_t)&&defined(HAVE_uintn_t)
/*
 * Register descriptors for physical memory absent from the boot mem_map.
 * Online publishes the complete range to the movable allocator. Offline only
 * succeeds after every page in the range has become free.
 */
extern mm_page_hotplug*mm_page_hotplug_register(uintn_t phys,size_t len);
extern int mm_page_hotplug_online(mm_page_hotplug*range);

/* A page-aligned stretch of a registered range that holds usable memory. */
typedef struct mm_page_hotplug_part{
	uintn_t phys;
	size_t len;
}mm_page_hotplug_part;

/*
 * Online a range of which only the parts are usable memory, sorted and
 * apart: they go to the allocator, and every other page keeps its unused
 * descriptor and is never handed out. Such a range cannot go offline, so
 * its parts serve kernel allocations as boot memory does.
 */
extern int mm_page_hotplug_online_parts(mm_page_hotplug*range,const mm_page_hotplug_part*parts,size_t count);

/*
 * Add RAM no physical map entry claims, as sorted, apart, page-aligned
 * parts: neighbours share hotplug ranges, which are mapped and onlined in
 * parts. The array is reordered. Gives the bytes added; spans may be NULL.
 */
extern size_t mm_hotplug_add_parts(mm_page_hotplug_part*parts,size_t count,size_t*spans);
/* The same for one stretch, less the pages a kexec handover marked unusable: one range and one map entry. */
extern size_t mm_hotplug_add_bank(uintn_t base,size_t len);
extern int mm_page_hotplug_offline(mm_page_hotplug*range);
extern int mm_page_hotplug_unregister(mm_page_hotplug*range);
#endif

#endif
