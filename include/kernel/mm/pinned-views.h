/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_PINNED_VIEWS_H
#define KERNEL_MM_PINNED_VIEWS_H

#include<kernel/mm/pinned.h>

typedef enum mm_pinned_view_operation{
	MM_PINNED_VIEWS_MAP,
	MM_PINNED_VIEWS_PROTECT,
	MM_PINNED_VIEWS_UNMAP,
}mm_pinned_view_operation;

typedef struct mm_pinned_view{
	struct mm_struct*mm;
	uintn_t address;
	size_t size;
	/* MAP only; every mapped view retains this backing independently. */
	mm_pinned_region*memory;
	size_t offset;
	/* MAP/PROTECT only. */
	uint32_t prot;
}mm_pinned_view;

/* Exact, nonoverlapping ranges in each MM; callers retain every MM/backing.
 * Preflight every range and prepare metadata before any mapping mutation.
 * Locks follow MM address order; one notifier interval per MM covers its
 * requested ranges. Subscribers must not enter another participating MM.
 * Failure leaves every view's mapping, rights and backing unchanged. */
extern int mm_pinned_views_apply(const mm_pinned_view*views,size_t count,mm_pinned_view_operation operation);

#endif
