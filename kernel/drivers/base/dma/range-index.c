// SPDX-License-Identifier: LGPL-3.0-or-later
/* An interval tree: every node knows how far the ranges below it reach. */

#include "range-index.h"

static dma_range *range_entry(avl_node *node)
{
	return node ? container_of(node, dma_range, node) : NULL;
}

/* Whether (scope, at) is below (other, to). */
static bool point_below(const void *scope, uint64_t at, const void *other, uint64_t to)
{
	return scope != other ? (uintptr_t)scope < (uintptr_t)other : at < to;
}

static void range_update(avl_node *node)
{
	dma_range *range = range_entry(node);

	dma_count_step();
	range->max_scope = range->scope;
	range->max_end = range->end;
	for (unsigned int side = 0; side < 2; side++) {
		dma_range *child = range_entry(side ? node->right : node->left);

		if (child && point_below(range->max_scope, range->max_end,
					 child->max_scope, child->max_end)) {
			range->max_scope = child->max_scope;
			range->max_end = child->max_end;
		}
	}
}

void dma_range_insert(avl_root *root, dma_range *range, const void *scope,
		      uint64_t start, size_t size, void *owner, void *item)
{
	avl_node **link = &root->node, *parent = NULL;

	if (!size)
		return;
	range->scope = scope;
	range->start = start;
	range->end = dma_range_last(start, size);
	range->owner = owner;
	range->item = item;
	while (*link) {
		dma_range *other = range_entry(*link);
		bool before = scope != other->scope || start != other->start ?
			point_below(scope, start, other->scope, other->start) :
			(uintptr_t)range < (uintptr_t)other;

		dma_count_step();
		parent = *link;
		link = before ? &parent->left : &parent->right;
	}
	avl_insert_augmented(root, &range->node, parent, link, range_update);
}

void dma_range_erase(avl_root *root, dma_range *range)
{
	/* A node that is in no tree has no height. */
	if (range->node.height)
		avl_erase_augmented(root, &range->node, range_update);
}

/* Whether any range below node reaches (scope, first). */
static bool reaches(avl_node *node, const void *scope, uint64_t first)
{
	dma_range *range = range_entry(node);

	return range && !point_below(range->max_scope, range->max_end, scope, first);
}

/* The lowest match below node, which reaches (scope, first). */
static dma_range *lowest(avl_node *node, const void *scope, uint64_t first, uint64_t last)
{
	while (node) {
		dma_range *range = range_entry(node);

		dma_count_step();
		/* A match on the left, or none here at all. */
		if (reaches(node->left, scope, first)) {
			node = node->left;
			continue;
		}
		if (point_below(scope, last, range->scope, range->start))
			break;
		if (range->scope == scope && range->end >= first)
			return range;
		node = reaches(node->right, scope, first) ? node->right : NULL;
	}
	return NULL;
}

dma_range *dma_range_first(const avl_root *root, const void *scope,
			   uint64_t first, uint64_t last)
{
	return reaches(root->node, scope, first) ? lowest(root->node, scope, first, last) : NULL;
}

dma_range *dma_range_next(dma_range *range, uint64_t first, uint64_t last)
{
	const void *scope = range->scope;
	avl_node *node = &range->node;

	for (;;) {
		if (reaches(node->right, scope, first))
			return lowest(node->right, scope, first, last);
		for (; node->parent && node->parent->right == node; node = node->parent)
			dma_count_step();
		node = node->parent;
		if (!node)
			return NULL;
		dma_count_step();
		range = range_entry(node);
		if (point_below(scope, last, range->scope, range->start))
			return NULL;
		if (range->scope == scope && range->end >= first)
			return range;
	}
}
