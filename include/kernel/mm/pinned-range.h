/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_PINNED_RANGE_H
#define KERNEL_MM_PINNED_RANGE_H

#include<kernel/mm/pinned.h>
#include<kernel/mm/page-range.h>

/* Creates one contiguous physical identity backing with an arbitrary page
 * count. Its lifetime and VMA references follow the normal pinned contract. */
extern mm_pinned_region*mm_pinned_alloc_range(const mm_page_range_request*request);
extern mm_pinned_region*mm_pinned_alloc_range_compact(const mm_page_range_request*request);
/* FIRST allocation with sleepable, bounded compaction of movable user pages. */
extern mm_pinned_region*mm_pinned_alloc_range_compact_any(const mm_page_range_request*request);
/* Backs a run already taken with mm_page_range_claim_free; the pages go back to
 * the allocator if the bookkeeping cannot be allocated. */
extern mm_pinned_region*mm_pinned_adopt_claimed(uintn_t start,size_t pages);

#endif
