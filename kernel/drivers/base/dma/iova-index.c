// SPDX-License-Identifier: LGPL-3.0-or-later
/* DMA addresses in use, in order of domain and address and of device and address. */

#include "iova-index.h"

static avl_root pages_by_iova, pages_by_device;

#ifdef CONFIG_SELFTEST
unsigned long dma_iommu_test_steps;
#define count_step() (dma_iommu_test_steps++)
#else
#define count_step() ((void)0)
#endif

static dma_iommu_page *iova_entry(avl_node *node)
{
	return node ? container_of(node, dma_iommu_page, by_iova) : NULL;
}

static dma_iommu_page *device_entry(avl_node *node)
{
	return node ? container_of(node, dma_iommu_page, by_device) : NULL;
}

/* Entries of several devices may cover one page: the address of the entry tells them apart. */
static bool iova_before(const dma_iommu_page *a, const dma_iommu_page *b)
{
	if (a->domain != b->domain)
		return (uintptr_t)a->domain < (uintptr_t)b->domain;
	if (a->iova != b->iova)
		return a->iova < b->iova;
	return (uintptr_t)a < (uintptr_t)b;
}

static bool device_before(const dma_iommu_page *a, const dma_iommu_page *b)
{
	if (a->dev != b->dev)
		return (uintptr_t)a->dev < (uintptr_t)b->dev;
	if (a->iova != b->iova)
		return a->iova < b->iova;
	return (uintptr_t)a < (uintptr_t)b;
}

static uint64_t largest_hole(avl_node *node)
{
	return node ? iova_entry(node)->largest_hole : 0;
}

static void iova_update(avl_node *node)
{
	dma_iommu_page *page = iova_entry(node);

	count_step();
	page->largest_hole = MAX(page->hole, MAX(largest_hole(node->left),
						 largest_hole(node->right)));
}

static avl_node *next_node(avl_node *node)
{
	count_step();
	if (node->right) {
		for (node = node->right; node->left; node = node->left)
			count_step();
		return node;
	}
	for (; node->parent && node->parent->right == node; node = node->parent)
		count_step();
	return node->parent;
}

static avl_node *previous_node(avl_node *node)
{
	count_step();
	if (node->left) {
		for (node = node->left; node->right; node = node->right)
			count_step();
		return node;
	}
	for (; node->parent && node->parent->left == node; node = node->parent)
		count_step();
	return node->parent;
}

/* The free space between two neighbors; none is counted below the first of a domain. */
static uint64_t hole_between(const dma_iommu_page *previous, const dma_iommu_page *page)
{
	if (!previous || previous->domain != page->domain ||
	    page->iova <= previous->iova || page->iova - previous->iova <= previous->size)
		return 0;
	return page->iova - previous->iova - previous->size;
}

static void set_hole(const dma_iommu_page *previous, dma_iommu_page *page)
{
	uint64_t hole;

	if (!page)
		return;
	hole = hole_between(previous, page);
	if (hole == page->hole)
		return;
	page->hole = hole;
	for (avl_node *node = &page->by_iova; node; node = node->parent)
		iova_update(node);
}

void dma_iova_link(dma_iommu_page *page)
{
	avl_node **link = &pages_by_iova.node, *parent = NULL;
	dma_iommu_page *previous = NULL, *next = NULL;

	while (*link) {
		count_step();
		parent = *link;
		if (iova_before(page, iova_entry(parent))) {
			next = iova_entry(parent);
			link = &parent->left;
		} else {
			previous = iova_entry(parent);
			link = &parent->right;
		}
	}
	page->hole = hole_between(previous, page);
	avl_insert_augmented(&pages_by_iova, &page->by_iova, parent, link, iova_update);
	set_hole(page, next);

	link = &pages_by_device.node;
	parent = NULL;
	while (*link) {
		count_step();
		parent = *link;
		link = device_before(page, device_entry(parent)) ? &parent->left : &parent->right;
	}
	avl_insert(&pages_by_device, &page->by_device, parent, link);
}

void dma_iova_unlink(dma_iommu_page *page)
{
	dma_iommu_page *previous = iova_entry(previous_node(&page->by_iova));
	dma_iommu_page *next = iova_entry(next_node(&page->by_iova));

	avl_erase_augmented(&pages_by_iova, &page->by_iova, iova_update);
	set_hole(previous, next);
	avl_erase(&pages_by_device, &page->by_device);
}

/* The last entry of the domain that starts at or below iova. */
static dma_iommu_page *last_from(const iommu_domain *domain, uint64_t iova)
{
	dma_iommu_page *found = NULL;

	for (avl_node *node = pages_by_iova.node; node;) {
		dma_iommu_page *page = iova_entry(node);

		count_step();
		if (page->domain == domain ? page->iova <= iova :
		    (uintptr_t)page->domain < (uintptr_t)domain) {
			found = page;
			node = node->right;
		} else {
			node = node->left;
		}
	}
	return found && found->domain == domain ? found : NULL;
}

static uint64_t last_byte(uint64_t iova, size_t size)
{
	return size - 1 > UINT64_MAX - iova ? UINT64_MAX : iova + (size - 1);
}

dma_iommu_page *dma_iova_first(const iommu_domain *domain, uint64_t iova)
{
	dma_iommu_page *found = NULL;

	for (avl_node *node = pages_by_iova.node; node;) {
		dma_iommu_page *page = iova_entry(node);

		count_step();
		if (page->domain == domain ? last_byte(page->iova, page->size) >= iova :
		    (uintptr_t)page->domain > (uintptr_t)domain) {
			found = page;
			node = node->left;
		} else {
			node = node->right;
		}
	}
	return found && found->domain == domain ? found : NULL;
}

dma_iommu_page *dma_iova_next(dma_iommu_page *page)
{
	dma_iommu_page *next = iova_entry(next_node(&page->by_iova));

	return next && next->domain == page->domain ? next : NULL;
}

dma_iommu_page *dma_iova_overlap(const iommu_domain *domain, uint64_t iova, size_t size)
{
	dma_iommu_page *page = size ? last_from(domain, last_byte(iova, size)) : NULL;

	return page && last_byte(page->iova, page->size) >= iova ? page : NULL;
}

/* The next entry, in any domain, with size bytes free below it. */
static dma_iommu_page *next_hole(dma_iommu_page *page, size_t size)
{
	avl_node *node = &page->by_iova;

	for (;;) {
		count_step();
		if (largest_hole(node->right) >= size) {
			node = node->right;
			while (largest_hole(node->left) >= size || iova_entry(node)->hole < size) {
				count_step();
				node = largest_hole(node->left) >= size ? node->left : node->right;
			}
			return iova_entry(node);
		}
		for (; node->parent && node->parent->right == node; node = node->parent)
			count_step();
		node = node->parent;
		if (!node || iova_entry(node)->hole >= size)
			return iova_entry(node);
	}
}

int dma_iova_find_free(const iommu_domain *domain, uint64_t iova, size_t size, uint64_t *found)
{
	dma_iommu_page *page = dma_iova_overlap(domain, iova, size), *next;

	*found = iova;
	if (!page)
		return 0;
	/* Entries do not overlap, so nothing below the end of the last one fits. */
	next = next_hole(page, size);
	if (next && next->domain == domain) {
		*found = next->iova - next->hole;
		return 0;
	}
	page = last_from(domain, UINT64_MAX);
	if (page->iova > UINT64_MAX - page->size)
		return ENOSPC;
	*found = page->iova + page->size;
	return 0;
}

dma_iommu_page *dma_iova_device_first(device *dev)
{
	dma_iommu_page *found = NULL;

	for (avl_node *node = pages_by_device.node; node;) {
		dma_iommu_page *page = device_entry(node);

		count_step();
		if ((uintptr_t)page->dev >= (uintptr_t)dev) {
			found = page;
			node = node->left;
		} else {
			node = node->right;
		}
	}
	return found;
}

dma_iommu_page *dma_iova_device_overlap(device *dev, uint64_t iova, size_t size)
{
	uint64_t last = last_byte(iova, size);
	dma_iommu_page *found = NULL;

	for (avl_node *node = pages_by_device.node; node;) {
		dma_iommu_page *page = device_entry(node);

		count_step();
		if (page->dev == dev ? page->iova <= last :
		    (uintptr_t)page->dev < (uintptr_t)dev) {
			found = page;
			node = node->right;
		} else {
			node = node->left;
		}
	}
	return found && found->dev == dev && last_byte(found->iova, found->size) >= iova ?
		found : NULL;
}
