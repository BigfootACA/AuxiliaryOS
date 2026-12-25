/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_BASE_DMA_RANGE_INDEX_H
#define KERNEL_DRIVERS_BASE_DMA_RANGE_INDEX_H

#include "dma-private.h"
#include <avltree.h>

/*
 * Ranges that may overlap, in order of scope and first byte.  The node is part
 * of its owner, and nothing about it changes while it is in a tree.
 */
typedef struct dma_range {
	avl_node node;
	const void *scope;
	/* The last byte is part of the range. */
	uint64_t start, end;
	/* The highest scope and last byte of the subtree. */
	const void *max_scope;
	uint64_t max_end;
	void *owner, *item;
} dma_range;

/* The last byte of size bytes from start; size is not zero. */
static inline uint64_t dma_range_last(uint64_t start, size_t size)
{
	return size - 1 > UINT64_MAX - start ? UINT64_MAX : start + (size - 1);
}

/* The caller locks the tree; none of these allocate.  An empty range is left out. */
extern void dma_range_insert(avl_root *root, dma_range *range, const void *scope,
			     uint64_t start, size_t size, void *owner, void *item);
extern void dma_range_erase(avl_root *root, dma_range *range);
/* The ranges of the scope that share a byte with first..last, lowest start first. */
extern dma_range *dma_range_first(const avl_root *root, const void *scope,
				  uint64_t first, uint64_t last);
extern dma_range *dma_range_next(dma_range *range, uint64_t first, uint64_t last);

#endif
