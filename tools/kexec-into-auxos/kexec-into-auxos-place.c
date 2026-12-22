// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos: where destinations go. A destination, and RAM claimed
 * for AuxOS, may take only pages nothing else can be using: runs claimed
 * from the allocator, or the boot blocks the running kernel is done with;
 * never anything under /reserved-memory or the new tree's reservations.
 */
#include <linux/gfp.h>
#include <linux/memblock.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <asm/sections.h>
#include "kexec-into-auxos-internal.h"

#define MAX_CLAIMS (64 + KEXEC_INTO_AUXOS_MAX_RAM)
static struct kexec_into_auxos_claim claims[MAX_CLAIMS];
static unsigned int claim_count;

void release_claims(void)
{
	for (unsigned int i = 0; i < claim_count; i++)
		free_contig_range(claims[i].pfn, claims[i].nr);
	claim_count = 0;
}

static bool claimed(unsigned long pfn)
{
	for (unsigned int i = 0; i < claim_count; i++)
		if (pfn >= claims[i].pfn && pfn < claims[i].pfn + claims[i].nr)
			return true;
	return false;
}

/*
 * Every placement the running kernel keeps under /reserved-memory, static
 * or dynamic, CMA included: memory a destination must never take, whatever
 * the loader passed. A free CMA page is not PageReserved, and a free page of
 * a reusable pool is the pool owner's.
 */
bool in_reserved_memory(u64 start, u64 end)
{
	struct device_node *rm = of_find_node_by_path("/reserved-memory"), *np;
	bool hit = false;

	for_each_available_child_of_node(rm, np) {
		struct reserved_mem *rmem = of_reserved_mem_lookup(np);
		struct resource res;

		if (rmem && rmem->size &&
		    (rmem->base > U64_MAX - rmem->size ||
		     overlaps(start, end, rmem->base, rmem->base + rmem->size)))
			hit = true;
		for (int i = 0; !hit && !of_address_to_resource(np, i, &res); i++) {
			/* an empty reg ends one below its start: U64_MAX when it starts at 0 */
			if (!resource_size(&res))
				continue;
			if (res.end == U64_MAX || overlaps(start, end, res.start, res.end + 1))
				hit = true;
		}
		if (hit) {
			of_node_put(np);
			break;
		}
	}
	of_node_put(rm);
	return hit;
}

static void full_mem_live_add(u64 start, u64 end)
{
	if (end <= start) {
		full_mem_live_full = true;
		return;
	}
	if (full_mem_live_n >= FULL_MEM_MAX_LIVE) {
		full_mem_live_full = true;
		return;
	}
	full_mem_live[full_mem_live_n++] = (struct kexec_into_auxos_run){ start, end };
}

/* Every placement and reg under the running /reserved-memory. */
void full_mem_collect_live(void)
{
	struct device_node *rm = of_find_node_by_path("/reserved-memory"), *np;

	full_mem_live_n = 0;
	full_mem_live_full = false;
	/* without the node nothing tells a carve-out from the kernel's own */
	if (!rm) {
		full_mem_live_full = true;
		return;
	}
	for_each_child_of_node(rm, np) {
		struct reserved_mem *rmem = of_reserved_mem_lookup(np);
		struct resource res;

		if (rmem && rmem->size) {
			if (rmem->base > U64_MAX - rmem->size)
				full_mem_live_full = true;
			else
				full_mem_live_add(rmem->base, rmem->base + rmem->size);
		}
		for (int i = 0; !of_address_to_resource(np, i, &res); i++) {
			if (!resource_size(&res))
				continue;
			if (res.end == U64_MAX)
				full_mem_live_full = true;
			else
				full_mem_live_add(res.start, res.end + 1);
		}
	}
	of_node_put(rm);
}

/*
 * The running kernel's record of where it put a reserved-memory node: the
 * only source for a dynamic node that no debugfs file describes.
 */
int lookup_reserved(struct kexec_into_auxos_reserved *req)
{
	struct device_node *rm = of_find_node_by_path("/reserved-memory"), *np;
	struct reserved_mem *rmem = NULL;

	if (!memchr(req->name, 0, sizeof(req->name))) {
		of_node_put(rm);
		return -EINVAL;
	}
	for_each_child_of_node(rm, np)
		if (!strcmp(kbasename(np->full_name), req->name)) {
			rmem = of_reserved_mem_lookup(np);
			of_node_put(np);
			break;
		}
	of_node_put(rm);
	if (!rmem || !rmem->size)
		return -ENOENT;
	if (!PAGE_ALIGNED(rmem->base) || rmem->base + rmem->size < rmem->base)
		return -ERANGE;
	req->base = rmem->base;
	req->size = rmem->size;
	return 0;
}

static bool overlaps_ranges(u64 start, u64 end)
{
	for (unsigned int i = 0; i < range_count; i++)
		if (ranges[i].end > ranges[i].start &&
		    overlaps(start, end, ranges[i].start, ranges[i].end))
			return true;
	return false;
}

/*
 * What the new kernel's tree reserves: memory Android has given back may
 * still be reserved there, and a payload must not sit in it.
 */
static bool overlaps_avoid(const struct kexec_into_auxos_plan *plan, u64 start, u64 end)
{
	for (unsigned int i = 0; i < plan->avoid_count; i++)
		if (overlaps(start, end, plan->avoid[i].start, plan->avoid[i].end))
			return true;
	return false;
}

/*
 * The order of a free block's head (PageBuddy), or -1. Upstream keeps the
 * order alone in page_private; some vendor 6.6 kernels add the free list's
 * migratetype above bit 16.
 */
int buddy_head_order(struct page *page)
{
	unsigned long v = page_private(page);

	if ((v & 0xffff) > MAX_ORDER || (v >> 16) >= MIGRATE_TYPES)
		return -1;
	return v & 0xffff;
}

/* Every page of [pfn, pfn + nr) free in the buddy allocator, one zone. */
static bool window_free(unsigned long pfn, unsigned long nr)
{
	unsigned long end = pfn + nr;

	if (!pfn_valid(pfn) || !pfn_valid(end - 1) ||
	    page_zone(pfn_to_page(pfn)) != page_zone(pfn_to_page(end - 1)))
		return false;
	while (pfn < end) {
		struct page *page;
		int order;

		if (!pfn_valid(pfn))
			return false;
		page = pfn_to_page(pfn);
		/* a 4 MB aligned walk only lands on the heads of free blocks */
		if (!PageBuddy(page) || is_migrate_cma_page(page))
			return false;
		order = buddy_head_order(page);
		if (order < 0)
			return false;
		pfn += 1UL << order;
	}
	return true;
}

/*
 * [pfn, pfn + nr) in one zone and clear of CMA: alloc_contig_range can
 * migrate the pages in use there, where no run is free already.
 */
static bool window_movable(unsigned long pfn, unsigned long nr)
{
	unsigned long end = pfn + nr;

	if (!pfn_valid(pfn) || !pfn_valid(end - 1) ||
	    page_zone(pfn_to_page(pfn)) != page_zone(pfn_to_page(end - 1)))
		return false;
	for (unsigned int i = 0; i < claim_count; i++)
		if (claims[i].pfn < end && pfn < claims[i].pfn + claims[i].nr)
			return false;
	for (; pfn < end; pfn += pageblock_nr_pages) {
		if (!pfn_valid(pfn))
			return false;
		if (is_migrate_cma_page(pfn_to_page(pfn)))
			return false;
	}
	return true;
}

/* Free already on the first pass, movable on the second. */
static bool window_usable(unsigned long pfn, unsigned long nr, bool migrate)
{
	if (migrate)
		return window_movable(pfn, nr);
	return window_free(pfn, nr);
}

/*
 * Place a destination where the allocator has a free run, lowest address
 * first, and claim it. Choosing an address and then claiming it fails on a
 * busy Android, where nearly every window holds a page nobody can move; a
 * run that is free already needs no migration. A long-running Android has
 * no free run that large left, though most of its memory is page cache and
 * anonymous pages that can move: then the windows that are movable are
 * tried, and alloc_contig_range migrates what is in them.
 */
int place_auto(const struct kexec_into_auxos_plan *plan, u64 len, u64 *dest)
{
	unsigned long nr = len >> PAGE_SHIFT, step = SZ_4M >> PAGE_SHIFT;
	unsigned long spfn, epfn;
	int i;

	if (claim_count == MAX_CLAIMS)
		return -E2BIG;
	for (int migrate = 0; migrate < 2; migrate++)
	for_each_mem_pfn_range(i, MAX_NUMNODES, &spfn, &epfn, NULL) {
		for (unsigned long pfn = ALIGN(spfn, step); pfn + nr <= epfn; pfn += step) {
			if (!window_usable(pfn, nr, migrate) ||
			    overlaps_ranges(PFN_PHYS(pfn), PFN_PHYS(pfn + nr)) ||
			    overlaps_avoid(plan, PFN_PHYS(pfn), PFN_PHYS(pfn + nr)) ||
			    in_reserved_memory(PFN_PHYS(pfn), PFN_PHYS(pfn + nr)))
				continue;
			if (alloc_contig_range(pfn, pfn + nr, MIGRATE_MOVABLE, GFP_KERNEL))
				continue;
			claims[claim_count++] = (struct kexec_into_auxos_claim){ pfn, nr };
			*dest = PFN_PHYS(pfn);
			return 0;
		}
		cond_resched();
	}
	return -ENOMEM;
}

/*
 * Claim free RAM for AuxOS: runs the allocator holds free right now, largest
 * first and below 4 GB first (32-bit DMA and coherent buffers need it), clear
 * of the destinations, the new tree's reservations, CMA and reserved memory.
 * A free buddy page is the running kernel's to give: memory lent to the TZ or
 * another VM is never on the free lists. When the free runs fall short, the
 * same sizes are tried again over movable windows, whose pages
 * alloc_contig_range migrates out.
 */
int claim_ram(struct kexec_into_auxos_plan *plan)
{
	static const unsigned long sizes[] = { SZ_64M, SZ_16M, SZ_4M };
	u64 got = 0;

	plan->ram_count = 0;
	for (unsigned int pass = 0; pass < 4 * ARRAY_SIZE(sizes) && got < plan->ram_want; pass++) {
		unsigned int s = pass % ARRAY_SIZE(sizes);
		u64 limit = pass % (2 * ARRAY_SIZE(sizes)) < ARRAY_SIZE(sizes) ? SZ_4G : U64_MAX;
		bool migrate = pass >= 2 * ARRAY_SIZE(sizes);
		unsigned long nr = sizes[s] >> PAGE_SHIFT;
		unsigned long spfn;
		unsigned long epfn;
		int i;

		for_each_mem_pfn_range(i, MAX_NUMNODES, &spfn, &epfn, NULL) {
			for (unsigned long pfn = ALIGN(spfn, nr); pfn + nr <= epfn; pfn += nr) {
				u64 start = PFN_PHYS(pfn);
				u64 end = PFN_PHYS(pfn + nr);

				if (got >= plan->ram_want || end > limit)
					break;
				if (plan->ram_count == KEXEC_INTO_AUXOS_MAX_RAM || claim_count == MAX_CLAIMS)
					return got ? 0 : -E2BIG;
				if (!window_usable(pfn, nr, migrate) ||
				    overlaps_ranges(start, end) ||
				    overlaps_avoid(plan, start, end) ||
				    in_reserved_memory(start, end))
					continue;
				if (alloc_contig_range(pfn, pfn + nr, MIGRATE_MOVABLE, GFP_KERNEL))
					continue;
				claims[claim_count++] = (struct kexec_into_auxos_claim){ pfn, nr };
				plan->ram[plan->ram_count].start = start;
				plan->ram[plan->ram_count].end = end;
				plan->ram_count++;
				got += end - start;
			}
			cond_resched();
		}
	}
	pr_info("kexec-into-auxos: claimed %llu MiB of free RAM in %u runs for AuxOS\n",
		got >> 20, plan->ram_count);
	return got ? 0 : -ENOMEM;
}

/*
 * The reserved memory a destination may take: what the bootloader loaded
 * and the running kernel is done with, its own Image and its initramfs.
 * Every other reservation (CMA, carveouts, memory lent to the TZ or a VM)
 * belongs to someone who may still use it.
 */
struct kexec_into_auxos_claim boot_blocks[2];
static unsigned int boot_block_count;

static bool chosen_u64(struct device_node *chosen, const char *name, u64 *v)
{
	int len;
	const __be32 *p = of_get_property(chosen, name, &len);

	if (!p || (len != 4 && len != 8))
		return false;
	*v = of_read_number(p, len / 4);
	return true;
}

void find_boot_blocks(void)
{
	struct device_node *chosen = of_find_node_by_path("/chosen");
	u64 start, end;

	boot_block_count = 0;
	start = __pa_symbol(_text);
	end = __pa_symbol(_end);
	boot_blocks[boot_block_count++] = (struct kexec_into_auxos_claim){
		PHYS_PFN(start), PHYS_PFN(PAGE_ALIGN(end)) - PHYS_PFN(start),
	};
	if (chosen && chosen_u64(chosen, "linux,initrd-start", &start) &&
	    chosen_u64(chosen, "linux,initrd-end", &end) && end > start)
		boot_blocks[boot_block_count++] = (struct kexec_into_auxos_claim){
			PHYS_PFN(start), PHYS_PFN(PAGE_ALIGN(end)) - PHYS_PFN(start),
		};
	of_node_put(chosen);
}

static bool in_boot_block(unsigned long pfn)
{
	for (unsigned int i = 0; i < boot_block_count; i++)
		if (pfn >= boot_blocks[i].pfn && pfn < boot_blocks[i].pfn + boot_blocks[i].nr)
			return true;
	return false;
}

/*
 * Every destination page must be one nothing else can be using: claimed
 * from the allocator, or reserved inside a boot block. PageReserved alone
 * proves neither ownership nor the absence of DMA.
 */
static bool destination_ok(unsigned long pfn)
{
	if (!pfn_valid(pfn))
		return false;
	if (claimed(pfn))
		return true;
	return PageReserved(pfn_to_page(pfn)) && in_boot_block(pfn);
}

int check_destinations(void)
{
	/* stand-ins until late_place() picks pages that are fit then */
	if (late)
		return 0;
	for (unsigned int i = 0; i < range_count; i++)
		for (u64 pa = ranges[i].start; pa < ranges[i].end; pa += PAGE_SIZE)
			if (!destination_ok(PHYS_PFN(pa))) {
				pr_err("kexec-into-auxos: destination page %#llx is neither claimed nor in a boot block\n", pa);
				return -EADDRINUSE;
			}
	return 0;
}

/*
 * A destination page the allocator owns (the running kernel's freed init
 * section lies under the Image, for one) could be anyone's, a DMA buffer
 * included. Take each such run from the allocator: if that succeeds nobody
 * else holds those pages or can get them until the jump; if not, refuse.
 */
int claim_destinations(void)
{
	if (late)
		return 0;
	for (unsigned int i = 0; i < range_count; i++) {
		unsigned long pfn = PHYS_PFN(ranges[i].start), end = PHYS_PFN(ranges[i].end);

		if (in_reserved_memory(ranges[i].start, ranges[i].end)) {
			pr_err("kexec-into-auxos: destination [%#llx, %#llx) overlaps reserved memory\n",
			       ranges[i].start, ranges[i].end);
			return -EADDRINUSE;
		}
		while (pfn < end) {
			unsigned long run;
			int r;

			if (!pfn_valid(pfn))
				return -EFAULT;
			if (claimed(pfn)) {
				pfn++;
				continue;
			}
			if (PageReserved(pfn_to_page(pfn))) {
				if (!in_boot_block(pfn)) {
					pr_err("kexec-into-auxos: destination page %#llx is reserved outside the boot blocks\n",
					       (u64)PFN_PHYS(pfn));
					return -EADDRINUSE;
				}
				pfn++;
				continue;
			}
			if (is_migrate_cma_page(pfn_to_page(pfn))) {
				pr_err("kexec-into-auxos: destination page %#llx is in a CMA pool\n",
				       (u64)PFN_PHYS(pfn));
				return -EADDRINUSE;
			}
			for (run = pfn; run < end && pfn_valid(run) && !claimed(run) &&
			     !PageReserved(pfn_to_page(run)) &&
			     !is_migrate_cma_page(pfn_to_page(run)); run++)
				;
			if (claim_count == MAX_CLAIMS)
				return -E2BIG;
			r = alloc_contig_range(pfn, run, MIGRATE_MOVABLE, GFP_KERNEL);
			if (r) {
				pr_err("kexec-into-auxos: cannot claim destination pages [%#llx, %#llx): %d\n",
				       (u64)PFN_PHYS(pfn), (u64)PFN_PHYS(run), r);
				return r;
			}
			claims[claim_count++] = (struct kexec_into_auxos_claim){ pfn, run - pfn };
			pr_debug("kexec-into-auxos: claimed [%#llx, %#llx)\n",
				(u64)PFN_PHYS(pfn), (u64)PFN_PHYS(run));
			pfn = run;
		}
	}
	return 0;
}
