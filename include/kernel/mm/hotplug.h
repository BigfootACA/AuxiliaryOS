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
extern int mm_page_hotplug_offline(mm_page_hotplug*range);
extern int mm_page_hotplug_unregister(mm_page_hotplug*range);
#endif

#endif
