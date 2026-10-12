/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_PAGE_ALLOC_PAGE_RANGE_PRIVATE_H
#define KERNEL_MM_PAGE_ALLOC_PAGE_RANGE_PRIVATE_H

#include<kernel/mm/page.h>

/* Caller owns page_lock; shares normal buddy merging and poison accounting. */
extern void mm_page_free_block_locked(page*first,unsigned order);

#endif
