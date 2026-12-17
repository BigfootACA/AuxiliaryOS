/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_PAGE_RANGE_H
#define KERNEL_MM_PAGE_RANGE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

/* An opaque range token owns these pages; ordinary free_pages must reject it. */
#define PAGE_FLAG_RANGE BIT(5)
/* A failed exact claim keeps currently free pages out until their owner is checked. */
#define PAGE_FLAG_QUARANTINE BIT(10)

typedef struct mm_page_range mm_page_range;

typedef enum mm_page_range_policy{
	MM_PAGE_RANGE_FIRST,
	MM_PAGE_RANGE_LAST,
	MM_PAGE_RANGE_EXACT,
	MM_PAGE_RANGE_POLICY_COUNT,
}mm_page_range_policy;

typedef struct mm_page_range_request{
	size_t pages;
	uintn_t minimum;
	uintn_t maximum;
	size_t alignment_pages;
	mm_page_range_policy policy;
}mm_page_range_request;

/* Bounds are physical bytes, maximum is inclusive. EXACT requires a page-
 * aligned minimum. Only currently free managed RAM can be acquired; no page
 * migration, reclaim, OOM victim or minimum-reserve consumption is implicit. */
extern mm_page_range*mm_page_range_alloc(const mm_page_range_request*request);
/* Remove currently free pages from a window without consuming the watermark. */
extern size_t mm_page_range_quarantine(uintn_t start,size_t pages);
/* Return quarantined pages in a window; other allocated pages are untouched. */
extern size_t mm_page_range_release_quarantine(uintn_t start,size_t pages);
extern bool mm_page_range_is_quarantined(uintn_t phys);
/* Explicit EXACT-only compaction: preserves movable private user mappings
 * before claiming their former physical pages. Kernel/pinned pages stay busy. */
extern mm_page_range*mm_page_range_alloc_compact(const mm_page_range_request*request);
/*
 * FIRST allocation followed by bounded compaction of candidate exact windows.
 * May sleep and migrate user mappings from a kernel helper task. Call only
 * from sleepable context with no spinlock, mm lock or PTE pointer held.
 */
extern mm_page_range*mm_page_range_alloc_compact_any(const mm_page_range_request*request);
/* Takes every currently free page of a physical window out of the allocator in
 * one atomic step. Bit i of map (pages bits) is set for each page taken; the
 * count is returned. A taken run is then wrapped with mm_page_range_adopt_claimed
 * (which releases it if no token can be allocated) or given back that way. */
extern size_t mm_page_range_claim_free(uintn_t start,size_t pages,uint64_t*map);
extern mm_page_range*mm_page_range_adopt_claimed(uintn_t start,size_t pages);
extern mm_page_range*mm_page_range_ref(mm_page_range*range);
extern void mm_page_range_unref(mm_page_range*range);
extern uintn_t mm_page_range_phys(const mm_page_range*range);
extern size_t mm_page_range_pages(const mm_page_range*range);

#endif
