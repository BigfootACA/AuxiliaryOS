/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_PINNED_H
#define KERNEL_MM_PINNED_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct mm_pinned_region mm_pinned_region;
struct mm_struct;
struct vm_area;

/* Owns non-movable RAM; every mapped VMA retains a reference. */
extern mm_pinned_region*mm_pinned_alloc(unsigned order);
/* The largest free block there is when none is that large. */
extern mm_pinned_region*mm_pinned_alloc_upto(unsigned order);
/* An order-0 page set with a virtually contiguous kernel alias. */
extern mm_pinned_region*mm_pinned_alloc_scattered(size_t pages);
/* A page-aligned contiguous view that retains its parent allocation. */
extern mm_pinned_region*mm_pinned_slice(mm_pinned_region*region,size_t offset,size_t size);
extern mm_pinned_region*mm_pinned_ref(mm_pinned_region*region);
extern void mm_pinned_unref(mm_pinned_region*region);
/* The first physical page; zero for scattered backing. */
extern uintn_t mm_pinned_phys(const mm_pinned_region*region);
/* The physical address of a byte offset within any pinned region. */
extern uintn_t mm_pinned_phys_at(const mm_pinned_region*region,size_t offset);
extern void*mm_pinned_data(const mm_pinned_region*region);
extern size_t mm_pinned_size(const mm_pinned_region*region);
extern int mm_map_pinned(struct mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot);
/* As mm_map_pinned, with extra area flags; only VM_NOWRITE is accepted. */
extern int mm_map_pinned_flags(struct mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot,uint32_t flags);
/* As mm_map_pinned_flags, without flushing deferred areas. */
extern int mm_map_pinned_flags_noflush(struct mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot,uint32_t flags,struct vm_area**released);
/* Derived page translations retain their slots, pins and empty page-table
 * branches across invalidation. Reusing a known slot does not allocate.
 * Inactive slots deny access; ordinary unmap/destruction releases them. */
extern int mm_map_pinned_cached_page(struct mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,uint32_t prot);
extern int mm_invalidate_pinned_cache(struct mm_struct*mm);
/* Validates full pinned coverage and prepares a split before any mutation. */
extern int mm_unmap_pinned(struct mm_struct*mm,uintn_t address,size_t size);
/* Validate complete populated pinned coverage and reserve boundary splits
 * before changing permissions. Failure preserves backing and old rights. */
extern int mm_protect_pinned(struct mm_struct*mm,uintn_t address,size_t size,uint32_t prot);
/* Masked updates preserve each VMA's other rights. ENOTSUP rejects rights
 * that this pinned mapping backend cannot enforce without readable access.
 * Optional changed is false on failure and on a fully validated no-op. */
extern int mm_update_pinned_protection(struct mm_struct*mm,uintn_t address,size_t size,uint32_t set,uint32_t clear,bool*changed);
/* Byte ranges may be unaligned. EXDEV means the covered rights differ. */
extern int mm_get_pinned_protection(struct mm_struct*mm,uintn_t address,size_t size,uint32_t*prot);

#endif
