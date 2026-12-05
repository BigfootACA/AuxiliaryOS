// SPDX-License-Identifier: GPL-2.0
/*
 * auxkexec: boot AuxOS from a running Android, RAM only.
 *
 * Built out of tree against the running GKI branch and loaded with KernelSU's
 * `ksud insmod`, which resolves every symbol through kallsyms; the module
 * calls several functions GKI does not export. See
 * docs/design/android-kexec.md.
 *
 * The loader streams the AuxOS Image, its initramfs and the device tree
 * through /dev/auxkexec, then arms it. On `reboot,auxkexec` the reboot
 * notifier shuts Android down as kexec does, powers the other CPUs off
 * through PSCI and jumps to a trampoline that turns the MMU off, copies the
 * pages to their destinations and enters the Image.
 */
#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/list.h>
#include <linux/memblock.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/page-isolation.h>
#include <linux/pagemap.h>
#include <linux/pci.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/sort.h>
#include <linux/syscore_ops.h>
#include <linux/umh.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/kallsyms.h>
#include <linux/bitmap.h>
#include <asm/cacheflush.h>
#include <asm/cputype.h>
#include <asm/daifflags.h>
#include <asm/memory.h>
#include <asm/pgtable-hwdef.h>
#include <asm/sections.h>
#include <asm/sysreg.h>
#include <asm/tlbflush.h>
#include "auxkexec.h"

/* Not exported by GKI; ksud resolves them through kallsyms. */
extern void migrate_to_reboot_cpu(void);
extern void device_shutdown(void);
extern void dcache_clean_inval_poc(unsigned long start, unsigned long end);
extern bool memblock_is_region_memory(phys_addr_t base, phys_addr_t size);
extern void emergency_restart(void);
extern void drain_local_pages(struct zone *zone);

/* The trampoline, position independent, from auxkexec-tramp.S. */
extern const char auxkexec_tramp[], auxkexec_tramp_end[];

/* One copy: a 4K page from src to dst. dst 0 ends the list, dst 1 chains to src. */
struct auxkexec_entry {
	u64 dst;
	u64 src;
};
#define ENTRIES_PER_PAGE (PAGE_SIZE / sizeof(struct auxkexec_entry))
#define ENTRY_END 0
#define ENTRY_NEXT 1

struct auxkexec_range {
	u64 start, end;		/* destination, [start, end) */
	bool filled;
};

static DEFINE_MUTEX(auxkexec_lock);
static struct auxkexec_range ranges[AUXKEXEC_MAX_SEGMENTS];
static unsigned int range_count;
static LIST_HEAD(owned_pages);		/* every page this module holds */
static struct page *list_head_page, *list_cur_page;
static unsigned int list_cur_index;
static struct page *tramp_page, *pgd_page, *empty_pgd_page, *zero_page_src;
static u64 entry_addr, dtb_addr;
static bool armed;
static struct file *plan_owner;	/* the open file a plan was declared through */

/* AUXKEXEC_PLAN_FULL_MEM: where the tree's /memory reg lands, and its runs. */
struct auxkexec_run {
	u64 start, end;
};
#define FULL_MEM_MAX_RUNS 16384	/* merged runs; a scan finds a few thousand */
static bool full_mem;
static u64 full_mem_reg;	/* destination address of the reg data */
static u32 full_mem_slots;
static struct auxkexec_run *full_mem_runs;
/* the new tree's reservations, from the plan: what AuxOS keeps reserved */
static struct auxkexec_run full_mem_avoid[AUXKEXEC_MAX_AVOID];
static unsigned int full_mem_avoid_n;
/*
 * What the running kernel keeps under /reserved-memory, static or dynamic:
 * a carve-out the new tree leaves out (a dump region, say) is still not
 * the kernel's own. Taken when the plan is set, since the jump cannot walk
 * the tree; past the table no reserved page is handed over at all.
 */
#define FULL_MEM_MAX_LIVE 256
static struct auxkexec_run full_mem_live[FULL_MEM_MAX_LIVE];
static unsigned int full_mem_live_n;
static bool full_mem_live_full;
/* one bit per pfn below max_pfn: a page behind a vmalloc area (full_mem_vm_mark()) */
static unsigned long *full_mem_vm_bits;
static unsigned long full_mem_vm_npfn;
static unsigned long *full_mem_vm_alloc(unsigned long *npfn);
/* the page-granular runs, and the hotplug list made of what /memory leaves */
#define FULL_MEM_MAX_FINE 65536
static struct auxkexec_run *full_mem_fine;
static __be64 *full_mem_extra;
static u64 full_mem_extra_reg;	/* destination address of the list's data */
static u32 full_mem_extra_slots;

static char *trigger = "auxkexec";
module_param(trigger, charp, 0400);
MODULE_PARM_DESC(trigger,
		 "debug: the reboot command that jumps; \"bootloader\" has Android record a fastboot boot first, so a reset out of a hung AuxOS stops in fastboot");

static bool keep_watchdog;
module_param(keep_watchdog, bool, 0400);
MODULE_PARM_DESC(keep_watchdog,
		 "debug: leave the Gunyah watchdog running across the jump, so a hang in AuxOS ends in a warm reset that keeps ramoops");

static char *skip_shutdown;
module_param(skip_shutdown, charp, 0400);
MODULE_PARM_DESC(skip_shutdown,
		 "debug: comma-separated platform drivers whose shutdown hook is dropped before device_shutdown(); qcom_scm's sets download mode NODUMP and halts the SPMI PMIC arbiter");

static bool fail_after_shutdown;
module_param(fail_after_shutdown, bool, 0400);
MODULE_PARM_DESC(fail_after_shutdown,
		 "test: take the failure path once Android is shut down (an emergency restart)");

/* Destination pages that were not reserved, taken from the allocator. */
struct auxkexec_claim {
	unsigned long pfn, nr;
};
#define MAX_CLAIMS (64 + AUXKEXEC_MAX_RAM)
static struct auxkexec_claim claims[MAX_CLAIMS];
static unsigned int claim_count;

static bool overlaps(u64 a0, u64 a1, u64 b0, u64 b1)
{
	return a0 < b1 && b0 < a1;
}

static bool phys_in_ranges(phys_addr_t pa)
{
	for (unsigned int i = 0; i < range_count; i++)
		if (pa + PAGE_SIZE > ranges[i].start && pa < ranges[i].end)
			return true;
	return false;
}

/*
 * A page the trampoline reads must survive the copy: none may lie inside a
 * destination. Rejected pages are held until allocation ends, so the
 * allocator does not hand them back at once.
 */
static struct page *alloc_safe_page(void)
{
	LIST_HEAD(rejected);
	struct page *page, *bad, *next;

	for (;;) {
		page = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!page)
			break;
		if (!phys_in_ranges(page_to_phys(page)) &&
		    page_to_phys(page) < BIT_ULL(39))
			break;
		list_add(&page->lru, &rejected);
	}
	list_for_each_entry_safe(bad, next, &rejected, lru) {
		list_del(&bad->lru);
		__free_page(bad);
	}
	if (page)
		list_add(&page->lru, &owned_pages);
	return page;
}

static void release_claims(void)
{
	for (unsigned int i = 0; i < claim_count; i++)
		free_contig_range(claims[i].pfn, claims[i].nr);
	claim_count = 0;
}

static void free_all(void)
{
	struct page *page, *tmp;

	release_claims();
	list_for_each_entry_safe(page, tmp, &owned_pages, lru) {
		list_del(&page->lru);
		__free_page(page);
	}
	list_head_page = list_cur_page = tramp_page = pgd_page = empty_pgd_page = NULL;
	zero_page_src = NULL;
	list_cur_index = 0;
	range_count = 0;
	entry_addr = dtb_addr = 0;
	armed = false;
	plan_owner = NULL;
	kvfree(full_mem_runs);
	full_mem_runs = NULL;
	kvfree(full_mem_fine);
	full_mem_fine = NULL;
	kvfree(full_mem_extra);
	full_mem_extra = NULL;
	kvfree(full_mem_vm_bits);
	full_mem_vm_bits = NULL;
	full_mem_vm_npfn = 0;
	full_mem = false;
	full_mem_reg = 0;
	full_mem_slots = 0;
	full_mem_extra_reg = 0;
	full_mem_extra_slots = 0;
	full_mem_avoid_n = 0;
}

static struct auxkexec_entry *list_slot(void)
{
	struct auxkexec_entry *slots;
	struct page *next;

	if (!list_cur_page) {
		list_head_page = list_cur_page = alloc_safe_page();
		if (!list_cur_page)
			return NULL;
		list_cur_index = 0;
	}
	slots = page_address(list_cur_page);
	if (list_cur_index == ENTRIES_PER_PAGE - 1) {
		/* the last slot chains to a new list page */
		next = alloc_safe_page();
		if (!next)
			return NULL;
		slots[list_cur_index] = (struct auxkexec_entry){
			.dst = ENTRY_NEXT, .src = page_to_phys(next),
		};
		list_cur_page = next;
		list_cur_index = 0;
		slots = page_address(next);
	}
	return &slots[list_cur_index++];
}

static bool claimed(unsigned long pfn);

/*
 * Every placement the running kernel keeps under /reserved-memory, static
 * or dynamic, CMA included: memory a destination must never take, whatever
 * the loader passed. A free CMA page is not PageReserved, and a free page of
 * a reusable pool is the pool owner's.
 */
static bool in_reserved_memory(u64 start, u64 end)
{
	struct device_node *rm = of_find_node_by_path("/reserved-memory"), *np;
	bool hit = false;

	for_each_available_child_of_node(rm, np) {
		struct reserved_mem *rmem = of_reserved_mem_lookup(np);
		struct resource res;

		if (rmem && rmem->size &&
		    overlaps(start, end, rmem->base, rmem->base + rmem->size))
			hit = true;
		for (int i = 0; !hit && !of_address_to_resource(np, i, &res); i++)
			if (overlaps(start, end, res.start, res.end + 1))
				hit = true;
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
	if (end <= start)
		return;
	if (full_mem_live_n >= FULL_MEM_MAX_LIVE) {
		full_mem_live_full = true;
		return;
	}
	full_mem_live[full_mem_live_n++] = (struct auxkexec_run){ start, end };
}

/* Every placement and reg under the running /reserved-memory. */
static void full_mem_collect_live(void)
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

		if (rmem && rmem->size)
			full_mem_live_add(rmem->base, rmem->base + rmem->size);
		for (int i = 0; !of_address_to_resource(np, i, &res); i++)
			full_mem_live_add(res.start, res.end + 1);
	}
	of_node_put(rm);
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
static bool overlaps_avoid(const struct auxkexec_plan *plan, u64 start, u64 end)
{
	for (unsigned int i = 0; i < plan->avoid_count; i++)
		if (overlaps(start, end, plan->avoid[i].start, plan->avoid[i].end))
			return true;
	return false;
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
		unsigned long order;

		if (!pfn_valid(pfn))
			return false;
		page = pfn_to_page(pfn);
		/* a 4 MB aligned walk only lands on the heads of free blocks */
		if (!PageBuddy(page) || is_migrate_cma_page(page))
			return false;
		order = page_private(page);
		if (order > MAX_ORDER)
			return false;
		pfn += 1UL << order;
	}
	return true;
}

/*
 * Place a destination where the allocator has a free run, lowest address
 * first, and claim it. Choosing an address and then claiming it fails on a
 * busy Android, where nearly every window holds a page nobody can move; a
 * run that is free already needs no migration.
 */
static int place_auto(const struct auxkexec_plan *plan, u64 len, u64 *dest)
{
	unsigned long nr = len >> PAGE_SHIFT, step = SZ_4M >> PAGE_SHIFT;
	unsigned long spfn, epfn;
	int i;

	if (claim_count == MAX_CLAIMS)
		return -E2BIG;
	for_each_mem_pfn_range(i, MAX_NUMNODES, &spfn, &epfn, NULL) {
		for (unsigned long pfn = ALIGN(spfn, step); pfn + nr <= epfn; pfn += step) {
			if (!window_free(pfn, nr) ||
			    overlaps_ranges(PFN_PHYS(pfn), PFN_PHYS(pfn + nr)) ||
			    overlaps_avoid(plan, PFN_PHYS(pfn), PFN_PHYS(pfn + nr)) ||
			    in_reserved_memory(PFN_PHYS(pfn), PFN_PHYS(pfn + nr)))
				continue;
			if (alloc_contig_range(pfn, pfn + nr, MIGRATE_MOVABLE, GFP_KERNEL))
				continue;
			claims[claim_count++] = (struct auxkexec_claim){ pfn, nr };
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
 * another VM is never on the free lists.
 */
static int claim_ram(struct auxkexec_plan *plan)
{
	static const unsigned long sizes[] = { SZ_64M, SZ_16M, SZ_4M };
	u64 got = 0;

	plan->ram_count = 0;
	for (unsigned int pass = 0; pass < 2 * ARRAY_SIZE(sizes) && got < plan->ram_want; pass++) {
		unsigned int s = pass % ARRAY_SIZE(sizes);
		u64 limit = pass < ARRAY_SIZE(sizes) ? SZ_4G : U64_MAX;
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
				if (plan->ram_count == AUXKEXEC_MAX_RAM || claim_count == MAX_CLAIMS)
					return got ? 0 : -E2BIG;
				if (!window_free(pfn, nr) ||
				    overlaps_ranges(start, end) ||
				    overlaps_avoid(plan, start, end) ||
				    in_reserved_memory(start, end))
					continue;
				if (alloc_contig_range(pfn, pfn + nr, MIGRATE_MOVABLE, GFP_KERNEL))
					continue;
				claims[claim_count++] = (struct auxkexec_claim){ pfn, nr };
				plan->ram[plan->ram_count].start = start;
				plan->ram[plan->ram_count].end = end;
				plan->ram_count++;
				got += end - start;
			}
			cond_resched();
		}
	}
	pr_info("auxkexec: claimed %llu MiB of free RAM in %u runs for AuxOS\n",
		got >> 20, plan->ram_count);
	return got ? 0 : -ENOMEM;
}

/*
 * Every destination is declared before any page is allocated; those given
 * as AUXKEXEC_DEST_AUTO are placed and claimed here, and their addresses
 * returned in the plan.
 */
static int set_plan(struct auxkexec_plan *plan)
{
	if (armed || range_count || !list_empty(&owned_pages))
		return -EBUSY;
	if (!plan->count || plan->count > AUXKEXEC_MAX_SEGMENTS ||
	    plan->avoid_count > AUXKEXEC_MAX_AVOID)
		return -EINVAL;
	/* the full map is found at the jump; claims would only shrink it */
	if (plan->flags & ~AUXKEXEC_PLAN_FULL_MEM ||
	    (plan->flags & AUXKEXEC_PLAN_FULL_MEM && plan->ram_want))
		return -EINVAL;
	full_mem = plan->flags & AUXKEXEC_PLAN_FULL_MEM;
	full_mem_avoid_n = full_mem ? plan->avoid_count : 0;
	for (unsigned int i = 0; i < full_mem_avoid_n; i++)
		full_mem_avoid[i] = (struct auxkexec_run){ plan->avoid[i].start, plan->avoid[i].end };
	if (full_mem)
		full_mem_collect_live();
	for (unsigned int i = 0; i < plan->count; i++) {
		u64 dest = plan->range[i].dest, len = plan->range[i].len;

		if (dest == AUXKEXEC_DEST_AUTO) {
			if (!len || PAGE_ALIGN(len) < len)
				return -EINVAL;
			ranges[i] = (struct auxkexec_range){ 0, 0 };	/* placed below */
			range_count = i + 1;
			continue;
		}
		if (!len || !PAGE_ALIGNED(dest) || dest + PAGE_ALIGN(len) < dest)
			return -EINVAL;
		if (!memblock_is_region_memory(dest, PAGE_ALIGN(len)))
			return -ERANGE;
		for (unsigned int j = 0; j < i; j++)
			if (overlaps(dest, dest + PAGE_ALIGN(len), ranges[j].start, ranges[j].end))
				return -EINVAL;
		ranges[i] = (struct auxkexec_range){
			.start = dest, .end = dest + PAGE_ALIGN(len),
		};
		range_count = i + 1;
	}
	for (unsigned int i = 0; i < plan->count; i++) {
		u64 len = PAGE_ALIGN(plan->range[i].len), dest;
		int r;

		if (plan->range[i].dest != AUXKEXEC_DEST_AUTO)
			continue;
		r = place_auto(plan, len, &dest);
		if (r) {
			pr_err("auxkexec: no free run of %#llx bytes to place a destination in\n", len);
			return r;
		}
		plan->range[i].dest = dest;
		ranges[i] = (struct auxkexec_range){ .start = dest, .end = dest + len };
	}
	if (plan->ram_want)
		return claim_ram(plan);
	return 0;
}

/*
 * Copy one declared destination's bytes into safe pages, once. The rest of
 * the destination (an Image's BSS and other tail past the file) is copied
 * from a zero page: nothing of Android's is left in it.
 */
static int add_segment(const struct auxkexec_segment *seg)
{
	u64 len = seg->len, done = 0;
	void __user *src = u64_to_user_ptr(seg->buf);
	struct auxkexec_range *range = NULL;

	if (armed)
		return -EBUSY;
	for (unsigned int i = 0; i < range_count; i++)
		if (ranges[i].start == seg->dest)
			range = &ranges[i];
	if (!range || range->filled || !len || PAGE_ALIGN(len) > range->end - range->start)
		return -EINVAL;
	if (seg->mem_slots && (!full_mem || full_mem_slots ||
	    seg->mem_slots > AUXKEXEC_MEM_SLOTS || seg->mem_reg & 3 ||
	    seg->mem_reg > len || (len - seg->mem_reg) / 16 < seg->mem_slots))
		return -EINVAL;
	if (seg->extra_slots && (!seg->mem_slots ||
	    seg->extra_slots > AUXKEXEC_EXTRA_SLOTS || seg->extra_reg & 3 ||
	    seg->extra_reg > len || (len - seg->extra_reg) / 16 < seg->extra_slots))
		return -EINVAL;
	if (seg->mem_slots) {
		full_mem_reg = seg->dest + seg->mem_reg;
		full_mem_slots = seg->mem_slots;
	}
	if (seg->extra_slots) {
		full_mem_extra_reg = seg->dest + seg->extra_reg;
		full_mem_extra_slots = seg->extra_slots;
	}
	range->filled = true;
	while (done < len) {
		struct auxkexec_entry *slot;
		struct page *page = alloc_safe_page();
		size_t chunk = min_t(u64, PAGE_SIZE, len - done);

		if (!page)
			return -ENOMEM;
		if (copy_from_user(page_address(page), src + done, chunk))
			return -EFAULT;
		slot = list_slot();
		if (!slot)
			return -ENOMEM;
		*slot = (struct auxkexec_entry){
			.dst = seg->dest + done, .src = page_to_phys(page),
		};
		done += chunk;
	}
	for (u64 pa = seg->dest + PAGE_ALIGN(len); pa < range->end; pa += PAGE_SIZE) {
		struct auxkexec_entry *slot;

		if (!zero_page_src && !(zero_page_src = alloc_safe_page()))
			return -ENOMEM;
		slot = list_slot();
		if (!slot)
			return -ENOMEM;
		*slot = (struct auxkexec_entry){ .dst = pa, .src = page_to_phys(zero_page_src) };
	}
	return 0;
}

static bool addr_in_ranges(u64 addr)
{
	for (unsigned int i = 0; i < range_count; i++)
		if (addr >= ranges[i].start && addr < ranges[i].end)
			return true;
	return false;
}

static bool claimed(unsigned long pfn)
{
	for (unsigned int i = 0; i < claim_count; i++)
		if (pfn >= claims[i].pfn && pfn < claims[i].pfn + claims[i].nr)
			return true;
	return false;
}

/*
 * The reserved memory a destination may take: what the bootloader loaded
 * and the running kernel is done with, its own Image and its initramfs.
 * Every other reservation (CMA, carveouts, memory lent to the TZ or a VM)
 * belongs to someone who may still use it.
 */
static struct auxkexec_claim boot_blocks[2];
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

static void find_boot_blocks(void)
{
	struct device_node *chosen = of_find_node_by_path("/chosen");
	u64 start, end;

	boot_block_count = 0;
	start = __pa_symbol(_text);
	end = __pa_symbol(_end);
	boot_blocks[boot_block_count++] = (struct auxkexec_claim){
		PHYS_PFN(start), PHYS_PFN(PAGE_ALIGN(end)) - PHYS_PFN(start),
	};
	if (chosen && chosen_u64(chosen, "linux,initrd-start", &start) &&
	    chosen_u64(chosen, "linux,initrd-end", &end) && end > start)
		boot_blocks[boot_block_count++] = (struct auxkexec_claim){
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

static int check_destinations(void)
{
	for (unsigned int i = 0; i < range_count; i++)
		for (u64 pa = ranges[i].start; pa < ranges[i].end; pa += PAGE_SIZE)
			if (!destination_ok(PHYS_PFN(pa))) {
				pr_err("auxkexec: destination page %#llx is neither claimed nor in a boot block\n", pa);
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
static int claim_destinations(void)
{
	for (unsigned int i = 0; i < range_count; i++) {
		unsigned long pfn = PHYS_PFN(ranges[i].start), end = PHYS_PFN(ranges[i].end);

		if (in_reserved_memory(ranges[i].start, ranges[i].end)) {
			pr_err("auxkexec: destination [%#llx, %#llx) overlaps reserved memory\n",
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
					pr_err("auxkexec: destination page %#llx is reserved outside the boot blocks\n",
					       (u64)PFN_PHYS(pfn));
					return -EADDRINUSE;
				}
				pfn++;
				continue;
			}
			if (is_migrate_cma_page(pfn_to_page(pfn))) {
				pr_err("auxkexec: destination page %#llx is in a CMA pool\n",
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
				pr_err("auxkexec: cannot claim destination pages [%#llx, %#llx): %d\n",
				       (u64)PFN_PHYS(pfn), (u64)PFN_PHYS(run), r);
				return r;
			}
			claims[claim_count++] = (struct auxkexec_claim){ pfn, run - pfn };
			pr_debug("auxkexec: claimed [%#llx, %#llx)\n",
				(u64)PFN_PHYS(pfn), (u64)PFN_PHYS(run));
			pfn = run;
		}
	}
	return 0;
}

/*
 * The trampoline page, a level-1 identity table for its 1 GB block, and an
 * empty table that holds TTBR0 while TCR changes.
 */
static int prepare_jump(void)
{
	size_t len = auxkexec_tramp_end - auxkexec_tramp;
	struct auxkexec_entry *end;
	u64 *pgd, pa;

	if (len > PAGE_SIZE)
		return -E2BIG;
	tramp_page = alloc_safe_page();
	pgd_page = alloc_safe_page();
	empty_pgd_page = alloc_safe_page();
	end = list_slot();
	if (!tramp_page || !pgd_page || !empty_pgd_page || !end)
		return -ENOMEM;
	*end = (struct auxkexec_entry){ .dst = ENTRY_END };
	memcpy(page_address(tramp_page), auxkexec_tramp, len);
	pa = page_to_phys(tramp_page);
	pgd = page_address(pgd_page);
	pgd[(pa >> 30) & 0x1ff] = (pa & ~(SZ_1G - 1)) | PMD_TYPE_SECT | PMD_SECT_AF |
		PMD_SECT_S | PMD_ATTRINDX(MT_NORMAL) | PMD_SECT_UXN;
	return 0;
}

/*
 * The running kernel's record of where it put a reserved-memory node: the
 * only source for a dynamic node that no debugfs file describes.
 */
static int lookup_reserved(struct auxkexec_reserved *req)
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

static long auxkexec_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct auxkexec_segment seg;
	struct auxkexec_plan *plan;
	struct auxkexec_arm req;
	struct auxkexec_reserved rsv;
	long r = 0;

	/* the device is 0600, but a passed descriptor must not leak the map */
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (cmd == AUXKEXEC_IOC_RESERVED) {
		if (copy_from_user(&rsv, (void __user *)arg, sizeof(rsv)))
			return -EFAULT;
		r = lookup_reserved(&rsv);
		if (!r && copy_to_user((void __user *)arg, &rsv, sizeof(rsv)))
			r = -EFAULT;
		return r;
	}
	mutex_lock(&auxkexec_lock);
	switch (cmd) {
	case AUXKEXEC_IOC_PLAN:
		plan = kmalloc(sizeof(*plan), GFP_KERNEL);
		if (!plan)
			r = -ENOMEM;
		else if (copy_from_user(plan, (void __user *)arg, sizeof(*plan)))
			r = -EFAULT;
		else
			r = set_plan(plan);
		if (!r && copy_to_user((void __user *)arg, plan, sizeof(*plan)))
			r = -EFAULT;
		if (!r)
			plan_owner = file;
		kfree(plan);
		break;
	case AUXKEXEC_IOC_SEGMENT:
		if (plan_owner != file)
			r = -EPERM;
		else if (copy_from_user(&seg, (void __user *)arg, sizeof(seg)))
			r = -EFAULT;
		else
			r = add_segment(&seg);
		break;
	case AUXKEXEC_IOC_ARM:
		if (plan_owner != file) {
			r = -EPERM;
			break;
		}
		if (copy_from_user(&req, (void __user *)arg, sizeof(req))) {
			r = -EFAULT;
			break;
		}
		if (armed || !list_head_page || !addr_in_ranges(req.entry) ||
		    !addr_in_ranges(req.dtb) || req.dtb & 7) {
			r = -EINVAL;
			break;
		}
		for (unsigned int i = 0; i < range_count; i++)
			if (!ranges[i].filled)
				r = -ENODATA;
		if (!r && full_mem) {
			/* the reg must lie in the tree the jump hands over */
			bool in_tree = false;
			bool extra_in_tree = !full_mem_extra_slots;

			for (unsigned int i = 0; i < range_count; i++) {
				if (req.dtb < ranges[i].start || req.dtb >= ranges[i].end)
					continue;
				if (full_mem_reg >= req.dtb &&
				    full_mem_reg + (u64)full_mem_slots * 16 <= ranges[i].end)
					in_tree = true;
				if (full_mem_extra_reg >= req.dtb &&
				    full_mem_extra_reg + (u64)full_mem_extra_slots * 16 <= ranges[i].end)
					extra_in_tree = true;
			}
			if (!full_mem_slots || !in_tree || !extra_in_tree)
				r = -EINVAL;
			else if (!(full_mem_runs = kvmalloc_array(FULL_MEM_MAX_RUNS,
					sizeof(*full_mem_runs), GFP_KERNEL)))
				r = -ENOMEM;
			else if (full_mem_extra_slots &&
				 (!(full_mem_fine = kvmalloc_array(FULL_MEM_MAX_FINE,
						sizeof(*full_mem_fine), GFP_KERNEL)) ||
				  !(full_mem_extra = kvcalloc(full_mem_extra_slots, 16, GFP_KERNEL))))
				r = -ENOMEM;
			/* without it vmalloc pages only stay out of the map */
			else
				full_mem_vm_bits = full_mem_vm_alloc(&full_mem_vm_npfn);
		}
		if (!r) {
			find_boot_blocks();
			r = claim_destinations();
		}
		if (!r)
			r = check_destinations();
		if (r)
			break;
		r = prepare_jump();
		if (r)
			break;
		entry_addr = req.entry;
		dtb_addr = req.dtb;
		armed = true;
		pr_info("auxkexec: armed: %u segments, entry %#llx, tree %#llx, trampoline %pa\n",
			range_count, entry_addr, dtb_addr, &(phys_addr_t){page_to_phys(tramp_page)});
		for (unsigned int i = 0; i < range_count; i++)
			pr_debug("auxkexec:   [%#llx, %#llx)\n", ranges[i].start, ranges[i].end);
		break;
	case AUXKEXEC_IOC_DISARM:
		free_all();
		pr_info("auxkexec: disarmed\n");
		break;
	default:
		r = -ENOTTY;
	}
	/*
	 * A failed step leaves nothing half built, but only the plan's own
	 * file (or a PLAN that found none) may tear it down: another opener's
	 * bad request must not free someone else's plan.
	 */
	if (r && cmd != AUXKEXEC_IOC_DISARM && !armed &&
	    (plan_owner == file || (cmd == AUXKEXEC_IOC_PLAN && !plan_owner)))
		free_all();
	mutex_unlock(&auxkexec_lock);
	return r;
}

static void clean_page(struct page *page)
{
	unsigned long va = (unsigned long)page_address(page);

	dcache_clean_inval_poc(va, va + PAGE_SIZE);
}

static void __noreturn jump(void)
{
	u64 tcr, tramp = page_to_phys(tramp_page);
	u64 list = page_to_phys(list_head_page);
	struct page *page;

	list_for_each_entry(page, &owned_pages, lru)
		clean_page(page);
	icache_inval_pou((unsigned long)page_address(tramp_page),
			 (unsigned long)page_address(tramp_page) + PAGE_SIZE);
	/*
	 * Identity-map the trampoline in TTBR0, 39-bit, then go there. As
	 * Linux's cpu_install_idmap(): an empty table in TTBR0 first (with
	 * hardware PAN it holds the last task's tables), TLB flushed, then TCR
	 * changed, the idmap installed and the TLB flushed again.
	 */
	write_sysreg(phys_to_ttbr(page_to_phys(empty_pgd_page)), ttbr0_el1);
	isb();
	local_flush_tlb_all();
	tcr = read_sysreg(tcr_el1);
	tcr &= ~(TCR_EPD0_MASK | TCR_T0SZ_MASK);
	tcr |= TCR_T0SZ(39);
	write_sysreg(tcr, tcr_el1);
	isb();
	write_sysreg(phys_to_ttbr(page_to_phys(pgd_page)), ttbr0_el1);
	isb();
	local_flush_tlb_all();
	asm volatile(
		"mov	x0, %0\n"
		"mov	x1, %1\n"
		"mov	x2, %2\n"
		"mov	x3, %4\n"
		"br	%3\n"
		: : "r"(list), "r"(entry_addr), "r"(dtb_addr), "r"(tramp),
		    "r"((u64)keep_watchdog)
		: "x0", "x1", "x2", "x3", "memory");
	unreachable();
}

#define GITS_CTLR		0x0
#define GITS_CTLR_ENABLED	BIT(0)
#define GITS_CTLR_QUIESCENT	BIT(31)

/*
 * An ITS keeps reading its device and collection tables from Android's
 * memory. AuxOS's ITS driver disables it only when it probes, after AuxOS
 * has started reusing that memory. Disable each now and wait for it to go
 * quiescent, as Linux's its_force_quiescent().
 */
static bool retire_its(void)
{
	struct device_node *np;
	bool ok = true;

	for_each_compatible_node(np, NULL, "arm,gic-v3-its") {
		void __iomem *base = of_iomap(np, 0);
		u32 ctlr;

		if (!base) {
			ok = false;
			continue;
		}
		ctlr = readl_relaxed(base + GITS_CTLR);
		if (ctlr & GITS_CTLR_ENABLED)
			writel_relaxed(ctlr & ~GITS_CTLR_ENABLED, base + GITS_CTLR);
		for (unsigned int us = 0; !(readl_relaxed(base + GITS_CTLR) & GITS_CTLR_QUIESCENT); us++) {
			if (us == USEC_PER_SEC) {
				ok = false;
				break;
			}
			udelay(1);
		}
		iounmap(base);
	}
	return ok;
}

static void __noreturn restart_now(const char *why)
{
	pr_emerg("auxkexec: %s; emergency restart\n", why);
	emergency_restart();
	for (;;)
		cpu_relax();
}

/*
 * AUXKEXEC_PLAN_FULL_MEM. On Gunyah, pages Android assigned to TZ or lent to
 * another VM (secure heaps, mem-buf, guest memory pinned by a VMM) leave its
 * stage 2, and AuxOS's first clear of one is a fatal SEA. Nothing marks all
 * of them, so take a page only when its state shows this CPU used it as
 * ordinary memory and no device can still reach it: free in the buddy
 * allocator, slab, a page table, or a file page-cache folio held by nothing
 * but its cache, mappings and private data, or a process's private folio held
 * only by its mappings. Shmem and dma-buf folios are left out: a display
 * Android leaves running may still fetch from them; so is a pinned folio, by
 * its extra references, and any isolated pageblock, which an allocation is
 * taking apart. CMA pageblocks are judged page by page like the rest: what a
 * CMA heap lent away is allocated, and its free pages are this CPU's. A 64 KiB block
 * goes to AuxOS only when every page in it qualifies: finer blocks give
 * more, but in runs too many for the reg's slots. Run with IRQs off and
 * only CPU 0 left, right before the jump.
 */
#define FULL_MEM_BLOCK_PAGES (SZ_64K >> PAGE_SHIFT)

enum full_mem_kind {
	FM_FREE, FM_FILE, FM_ANON, FM_SLAB, FM_TABLE, FM_KERNEL, FM_VMALLOC, FM_FENCED, FM_OTHER, FM_KINDS
};

/*
 * The pages behind every vmalloc area (VM_ALLOC) the running kernel holds:
 * its own memory, which no device reads once it shut down, as its slab is.
 * One bit per pfn below max_pfn, marked right before a scan.
 */
extern struct list_head vmap_area_list;
extern spinlock_t vmap_area_lock;

static unsigned long *full_mem_vm_alloc(unsigned long *npfn)
{
	*npfn = max_pfn;
	return kvcalloc(BITS_TO_LONGS(*npfn), sizeof(unsigned long), GFP_KERNEL);
}

/*
 * The vmalloc users whose memory is CPU-only by construction: no device is
 * given it. Anything else (a driver's or a wrapper's area) stays out, as an
 * area mapped for DMA looks the same from its pages.
 */
static const struct {
	const char *name;
	const char *module;	/* NULL: built into the kernel, no " [..]" */
} full_mem_vm_users[] = {
	{ "f2fs_build_segment_manager" },	/* in-memory SIT and free bitmaps */
	{ "kernel_clone" }, { "fork_idle" },	/* task stacks (VMAP_STACK) */
	{ "disksize_store", "zram" },		/* zram's slot table; data is zsmalloc pages */
	{ "load_module" },			/* module text, data and bss */
	{ "__arm64_sys_swapon" },		/* swap_map and cluster info */
	{ "pcpu_create_chunk" },		/* per-CPU areas */
	{ "bpf_jit_alloc_exec" }, { "bpf_prog_alloc_no_stats" }, { "htab_map_alloc" },
};

/*
 * Whether a kallsyms name is one of the users. The function name is what
 * comes before a compiler suffix (".cfi", ".lto_priv.0") or the module part
 * (" [zram]"), and the module must be the user's own: none for a built-in
 * user, so a same-named function in another module never qualifies.
 */
static bool full_mem_vm_listed(const char *sym)
{
	size_t len = strcspn(sym, " .");
	const char *module = strstr(sym, " [");
	size_t module_len = 0;

	/* the module part is exactly " [name]" at the end */
	if (module) {
		module += 2;
		module_len = strlen(module);
		if (!module_len || module[module_len - 1] != ']')
			return false;
		module_len--;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(full_mem_vm_users); i++) {
		const char *want = full_mem_vm_users[i].module;

		if (strlen(full_mem_vm_users[i].name) != len ||
		    strncmp(sym, full_mem_vm_users[i].name, len))
			continue;
		/* a built-in user from a module, or a module user from elsewhere, is not it */
		if (!want != !module)
			continue;
		if (want && (strlen(want) != module_len || strncmp(module, want, module_len)))
			continue;
		return true;
	}
	return false;
}

static bool full_mem_vm_core(unsigned long caller)
{
	char name[KSYM_SYMBOL_LEN];

	sprint_symbol_no_offset(name, caller);
	return full_mem_vm_listed(name);
}

static void full_mem_vm_mark(unsigned long *bits, unsigned long npfn)
{
	struct vmap_area *va;

	bitmap_zero(bits, npfn);
	list_for_each_entry(va, &vmap_area_list, list) {
		struct vm_struct *vm = va->vm;

		/* vm_map_ram areas have no vm; an area being set up is not whole yet */
		if (!vm || !(vm->flags & VM_ALLOC) || (vm->flags & VM_UNINITIALIZED) || !vm->pages)
			continue;
		/*
		 * Only the CPU-only users above: any other area may be a buffer
		 * a device reaches through an IOMMU, which nothing here could see.
		 */
		if (!full_mem_vm_core((unsigned long)vm->caller))
			continue;
		for (unsigned int i = 0; i < vm->nr_pages; i++) {
			unsigned long pfn = vm->pages[i] ? page_to_pfn(vm->pages[i]) : npfn;

			if (pfn < npfn)
				__set_bit(pfn, bits);
		}
	}
}

/*
 * A reserved page that neither the new tree nor the running kernel's
 * /reserved-memory reserves is the running kernel's own: its image,
 * memmap, early page tables and memblock allocations. Either tree naming
 * it keeps it: a carve-out the new tree omits is still a device's.
 */
static bool full_mem_reserved_ours(unsigned long pfn)
{
	u64 start = PFN_PHYS(pfn);

	if (!full_mem_avoid_n || full_mem_live_full)
		return false;
	for (unsigned int i = 0; i < full_mem_avoid_n; i++)
		if (overlaps(start, start + PAGE_SIZE, full_mem_avoid[i].start, full_mem_avoid[i].end))
			return false;
	for (unsigned int i = 0; i < full_mem_live_n; i++)
		if (overlaps(start, start + PAGE_SIZE, full_mem_live[i].start, full_mem_live[i].end))
			return false;
	return true;
}

struct full_mem_scan {
	unsigned int n;
	unsigned int fine_n;	/* page-granular runs, when full_mem_fine is set */
	u64 fine_lost;		/* bytes of them past FULL_MEM_MAX_FINE */
	unsigned long buddy_left;	/* tail pages of the free block just seen */
	unsigned long next_pfn;
	u64 ram, usable;
	const unsigned long *vm_bits;	/* full_mem_vm_mark()'s, or NULL */
	unsigned long vm_npfn;
	u64 pages[FM_KINDS];
	u64 cma_pages;		/* pages that qualify inside CMA pageblocks */
	u64 fine_pages;		/* pages that qualify, page by page */
	/* what the pages left out are: no struct page, reserved, shmem, other LRU, kernel */
	u64 other[5];
};

enum { FM_OTHER_INVALID, FM_OTHER_RESERVED, FM_OTHER_SHMEM, FM_OTHER_LRU, FM_OTHER_KERNEL };

/* A survey only counts: the runs arrays belong to the jump. */
static bool survey_running;
static void full_mem_print_kinds(const struct full_mem_scan *sc);

/* A file folio nobody else holds: what the page-migration expected count allows. */
static bool full_mem_file_quiet(struct folio *folio)
{
	long expected;

	if (!folio_test_lru(folio) || folio_test_swapbacked(folio) ||
	    folio_test_unevictable(folio) || folio_test_mlocked(folio) || !folio_mapping(folio))
		return false;
	expected = folio_nr_pages(folio) + folio_mapcount(folio) +
		   (folio_test_private(folio) ? 1 : 0);
	return folio_ref_count(folio) == expected;
}

/*
 * A process's private folio nobody else holds: only its mappings and, while
 * in the swap cache, that cache. A pinned (GUP) or device-imported folio
 * carries extra references and is left out.
 */
static bool full_mem_anon_quiet(struct folio *folio)
{
	long expected;

	if (!folio_test_lru(folio) || !folio_test_anon(folio) ||
	    folio_test_unevictable(folio) || folio_test_mlocked(folio))
		return false;
	expected = folio_mapcount(folio);
	if (folio_test_swapcache(folio))
		expected += folio_nr_pages(folio);
	return folio_ref_count(folio) == expected;
}

static enum full_mem_kind full_mem_classify(struct full_mem_scan *sc, unsigned long pfn)
{
	struct folio *folio;
	struct page *page;

	if (sc->buddy_left && sc->next_pfn == pfn) {
		sc->buddy_left--;
		return FM_FREE;
	}
	sc->buddy_left = 0;
	if (!pfn_valid(pfn)) {
		sc->other[FM_OTHER_INVALID]++;
		return FM_OTHER;
	}
	page = pfn_to_page(pfn);
	if (PageBuddy(page)) {
		unsigned long order = page_private(page);

		if (order <= MAX_ORDER)
			sc->buddy_left = (1UL << order) - 1;
		return FM_FREE;
	}
	if (PageReserved(page)) {
		if (full_mem_reserved_ours(pfn))
			return FM_KERNEL;
		sc->other[FM_OTHER_RESERVED]++;
		return FM_OTHER;
	}
	folio = page_folio(page);
	if (folio_test_slab(folio))
		return FM_SLAB;
	if (PageTable(page))
		return FM_TABLE;
	/*
	 * vmalloc holds a page with its one reference and maps it only in the
	 * kernel: another reference (a pin) or a user mapping (vmalloc_user,
	 * vm_insert_page) means someone else may still use it.
	 */
	if (sc->vm_bits && pfn < sc->vm_npfn && test_bit(pfn, sc->vm_bits) &&
	    !folio_test_lru(folio) && page_ref_count(page) == 1 && !page_mapped(page))
		return FM_VMALLOC;
	if (full_mem_file_quiet(folio))
		return FM_FILE;
	if (full_mem_anon_quiet(folio))
		return FM_ANON;
	if (!folio_test_lru(folio))
		sc->other[FM_OTHER_KERNEL]++;
	else if (folio_test_swapbacked(folio) && !folio_test_anon(folio))
		sc->other[FM_OTHER_SHMEM]++;
	else
		sc->other[FM_OTHER_LRU]++;
	return FM_OTHER;
}

/* An isolated pageblock is in the middle of a contiguous allocation. */
static bool full_mem_block_fenced(unsigned long blk)
{
	for (unsigned long pfn = blk; pfn < blk + FULL_MEM_BLOCK_PAGES; pfn += pageblock_nr_pages) {
		if (!pfn_valid(pfn))
			return true;
		if (is_migrate_isolate(get_pageblock_migratetype(pfn_to_page(pfn))))
			return true;
	}
	return false;
}

static bool full_mem_block_cma(unsigned long blk)
{
	return is_migrate_cma(get_pageblock_migratetype(pfn_to_page(blk)));
}

/* The scan's runs; the last AUXKEXEC_MAX_SEGMENTS slots stay for the destinations. */
static void full_mem_add(struct full_mem_scan *sc, u64 start, u64 end)
{
	if (survey_running)
		return;
	if (sc->n && full_mem_runs[sc->n - 1].end == start) {
		full_mem_runs[sc->n - 1].end = end;
		return;
	}
	if (sc->n < FULL_MEM_MAX_RUNS - AUXKEXEC_MAX_SEGMENTS)
		full_mem_runs[sc->n++] = (struct auxkexec_run){ start, end };
}

/* One more usable page in the page-granular runs. */
static void full_mem_fine_add(struct full_mem_scan *sc, unsigned long pfn)
{
	u64 start = PFN_PHYS(pfn);

	if (!full_mem_fine || survey_running)
		return;
	if (sc->fine_n && full_mem_fine[sc->fine_n - 1].end == start) {
		full_mem_fine[sc->fine_n - 1].end = start + PAGE_SIZE;
		return;
	}
	if (sc->fine_n < FULL_MEM_MAX_FINE)
		full_mem_fine[sc->fine_n++] = (struct auxkexec_run){ start, start + PAGE_SIZE };
	else
		sc->fine_lost += PAGE_SIZE;
}

static int full_mem_walk(unsigned long start_pfn, unsigned long nr, void *arg)
{
	struct full_mem_scan *sc = arg;
	unsigned long end_pfn = start_pfn + nr;

	sc->ram += (u64)nr << PAGE_SHIFT;
	for (unsigned long blk = ALIGN(start_pfn, FULL_MEM_BLOCK_PAGES);
	     blk + FULL_MEM_BLOCK_PAGES <= end_pfn; blk += FULL_MEM_BLOCK_PAGES) {
		u64 count[FM_KINDS] = {};
		bool ok;

		if (full_mem_block_fenced(blk)) {
			sc->buddy_left = 0;
			sc->pages[FM_FENCED] += FULL_MEM_BLOCK_PAGES;
			continue;
		}
		/* every page, so a free block's tail is followed across blocks */
		for (unsigned long pfn = blk; pfn < blk + FULL_MEM_BLOCK_PAGES; pfn++) {
			enum full_mem_kind kind = full_mem_classify(sc, pfn);

			count[kind]++;
			if (kind != FM_OTHER) {
				sc->fine_pages++;
				full_mem_fine_add(sc, pfn);
			}
			sc->next_pfn = pfn + 1;
		}
		ok = !count[FM_OTHER];
		if (full_mem_block_cma(blk))
			sc->cma_pages += FULL_MEM_BLOCK_PAGES - count[FM_OTHER];
		for (int k = 0; k < FM_KINDS; k++)
			sc->pages[k] += ok || k == FM_OTHER ? count[k] : 0;
		if (ok) {
			full_mem_add(sc, PFN_PHYS(blk), PFN_PHYS(blk + FULL_MEM_BLOCK_PAGES));
			sc->usable += SZ_64K;
		}
	}
	return 0;
}

static int cmp_run_start(const void *a, const void *b)
{
	const struct auxkexec_run *x = a, *y = b;

	return x->start < y->start ? -1 : x->start > y->start;
}

static int cmp_run_size_desc(const void *a, const void *b)
{
	const struct auxkexec_run *x = a, *y = b;
	u64 sx = x->end - x->start, sy = y->end - y->start;

	return sx < sy ? 1 : sx > sy ? -1 : 0;
}

static bool run_has_destination(const struct auxkexec_run *run)
{
	for (unsigned int i = 0; i < range_count; i++)
		if (overlaps(run->start, run->end, ranges[i].start, ranges[i].end))
			return true;
	return false;
}

/* The staged copy of destination page dst: the page the trampoline copies it from. */
static void *staged_page(u64 dst)
{
	struct auxkexec_entry *slots = page_address(list_head_page);

	for (unsigned int i = 0;; i++) {
		if (slots[i].dst == ENTRY_END)
			return NULL;
		if (slots[i].dst == ENTRY_NEXT) {
			slots = phys_to_virt(slots[i].src);
			i = -1U;
			continue;
		}
		if (slots[i].dst == dst)
			return phys_to_virt(slots[i].src);
	}
}

static bool staged_write(u64 dst, const void *buf, size_t len)
{
	while (len) {
		size_t off = dst & ~PAGE_MASK, chunk = min_t(size_t, len, PAGE_SIZE - off);
		void *page = staged_page(dst - off);

		if (!page)
			return false;
		memcpy(page + off, buf, chunk);
		dst += chunk;
		buf += chunk;
		len -= chunk;
	}
	return true;
}

/*
 * The hotplug list: every page-granular run less what the kept /memory runs
 * (sorted by start) hold, up to the list's slots, written over its staged
 * data. Gives the bytes listed.
 */
static int full_mem_write_extra(unsigned int fine_n, unsigned int kept_n, u64 *listed,
				unsigned int *count)
{
	unsigned int n = 0, k = 0;

	*listed = 0;
	for (unsigned int i = 0; i < fine_n && n < full_mem_extra_slots; i++) {
		u64 start = full_mem_fine[i].start, end = full_mem_fine[i].end;

		while (start < end && n < full_mem_extra_slots) {
			u64 stop = end;

			while (k < kept_n && full_mem_runs[k].end <= start)
				k++;
			if (k < kept_n && full_mem_runs[k].start <= start) {
				start = min(end, full_mem_runs[k].end);
				continue;
			}
			if (k < kept_n && full_mem_runs[k].start < end)
				stop = full_mem_runs[k].start;
			full_mem_extra[n * 2] = cpu_to_be64(start);
			full_mem_extra[n * 2 + 1] = cpu_to_be64(stop - start);
			*listed += stop - start;
			n++;
			start = stop;
		}
	}
	*count = n;
	return staged_write(full_mem_extra_reg, full_mem_extra,
			    (size_t)full_mem_extra_slots * 16) ? 0 : -EFAULT;
}

/*
 * Scan, add the destinations exactly (their blocks are allocated, so the scan
 * leaves them out), keep the runs holding a destination and then the largest
 * that fit, and write them over the staged /memory reg; then the hotplug list.
 */
static int full_mem_rewrite(void)
{
	struct full_mem_scan sc = {};
	unsigned int keep = 0, merged = 0, scanned;
	u64 kept = 0;

	drain_local_pages(NULL);
	/* only this CPU is left and IRQs are off: the vmap list holds still */
	if (full_mem_vm_bits) {
		full_mem_vm_mark(full_mem_vm_bits, full_mem_vm_npfn);
		sc.vm_bits = full_mem_vm_bits;
		sc.vm_npfn = full_mem_vm_npfn;
	}
	walk_system_ram_range(0, PHYS_PFN(1ULL << 40), &sc, full_mem_walk);
	scanned = sc.n;
	/* full_mem_add() left room for every destination */
	for (unsigned int i = 0; i < range_count; i++)
		full_mem_runs[sc.n++] = (struct auxkexec_run){ ranges[i].start, ranges[i].end };
	sort(full_mem_runs, sc.n, sizeof(*full_mem_runs), cmp_run_start, NULL);
	for (unsigned int i = 0; i < sc.n; i++) {
		if (merged && full_mem_runs[i].start <= full_mem_runs[merged - 1].end) {
			full_mem_runs[merged - 1].end = max(full_mem_runs[merged - 1].end,
							    full_mem_runs[i].end);
			continue;
		}
		full_mem_runs[merged++] = full_mem_runs[i];
	}
	if (merged > full_mem_slots) {
		for (unsigned int i = 0; i < merged; i++)
			if (run_has_destination(&full_mem_runs[i]))
				swap(full_mem_runs[i], full_mem_runs[keep++]);
		sort(full_mem_runs + keep, merged - keep, sizeof(*full_mem_runs),
		     cmp_run_size_desc, NULL);
		merged = full_mem_slots;
		sort(full_mem_runs, merged, sizeof(*full_mem_runs), cmp_run_start, NULL);
	}
	/* AuxOS must find its Image, initramfs and tree inside its own map */
	for (unsigned int i = 0; i < range_count; i++) {
		bool covered = false;

		for (unsigned int j = 0; j < merged; j++)
			if (full_mem_runs[j].start <= ranges[i].start &&
			    ranges[i].end <= full_mem_runs[j].end)
				covered = true;
		if (!covered)
			return -ENOSPC;
	}
	for (unsigned int i = 0; i < full_mem_slots; i++) {
		__be64 cell[2] = { 0, 0 };

		if (i < merged) {
			cell[0] = cpu_to_be64(full_mem_runs[i].start);
			cell[1] = cpu_to_be64(full_mem_runs[i].end - full_mem_runs[i].start);
			kept += full_mem_runs[i].end - full_mem_runs[i].start;
		}
		if (!staged_write(full_mem_reg + i * sizeof(cell), cell, sizeof(cell)))
			return -EFAULT;
	}
	if (full_mem_extra_slots) {
		unsigned int extra_n;
		u64 extra;

		if (full_mem_write_extra(sc.fine_n, merged, &extra, &extra_n))
			return -EFAULT;
		pr_debug("auxkexec: hotplug list: %llu MiB in %u runs (%llu MiB past the scan's room)\n",
			 extra >> 20, extra_n, sc.fine_lost >> 20);
	}
	pr_debug("auxkexec: full memory: RAM %llu MiB, %llu MiB ours in %u runs, %llu MiB in %u runs for AuxOS\n",
		 sc.ram >> 20, sc.usable >> 20, scanned, kept >> 20, merged);
	full_mem_print_kinds(&sc);
	return kept ? 0 : -ENOSPC;
}

/* What a scan found, by kind, and what the pages it left out are. */
static void full_mem_print_kinds(const struct full_mem_scan *sc)
{
	pr_debug("auxkexec: full memory by kind (MiB): free %llu file %llu anon %llu slab %llu pgtable %llu kernel-reserved %llu vmalloc %llu; left out: isolated %llu, other %llu\n",
		 (sc->pages[FM_FREE] << PAGE_SHIFT) >> 20, (sc->pages[FM_FILE] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_ANON] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_SLAB] << PAGE_SHIFT) >> 20, (sc->pages[FM_TABLE] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_KERNEL] << PAGE_SHIFT) >> 20, (sc->pages[FM_VMALLOC] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_FENCED] << PAGE_SHIFT) >> 20, (sc->pages[FM_OTHER] << PAGE_SHIFT) >> 20);
	pr_debug("auxkexec: other pages (MiB): no struct page %llu, reserved %llu, shmem %llu, held LRU %llu, kernel %llu; page by page %llu qualify, %llu of them in CMA\n",
		 (sc->other[FM_OTHER_INVALID] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_RESERVED] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_SHMEM] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_LRU] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_KERNEL] << PAGE_SHIFT) >> 20,
		 (sc->fine_pages << PAGE_SHIFT) >> 20,
		 (sc->cma_pages << PAGE_SHIFT) >> 20);
}

/*
 * debug: writing 1 runs the jump's scan on the live system and prints what
 * it finds, so the memory AuxOS would miss can be looked at without a jump.
 * Pages change state meanwhile, so the counts are an estimate.
 */
static int survey_set(const char *val, const struct kernel_param *kp)
{
	struct full_mem_scan *sc;
	unsigned long *bits;

	if (!sysfs_streq(val, "1"))
		return -EINVAL;
	sc = kzalloc(sizeof(*sc), GFP_KERNEL);
	if (!sc)
		return -ENOMEM;
	sc->vm_bits = bits = full_mem_vm_alloc(&sc->vm_npfn);
	if (bits) {
		spin_lock(&vmap_area_lock);
		full_mem_vm_mark(bits, sc->vm_npfn);
		spin_unlock(&vmap_area_lock);
	}
	mutex_lock(&auxkexec_lock);
	/* an armed plan's runs are the jump's; the survey only counts */
	survey_running = true;
	walk_system_ram_range(0, PHYS_PFN(1ULL << 40), sc, full_mem_walk);
	survey_running = false;
	mutex_unlock(&auxkexec_lock);
	kvfree(bits);
	pr_debug("auxkexec: survey: RAM %llu MiB, %llu MiB in 64 KiB blocks\n",
		 sc->ram >> 20, sc->usable >> 20);
	full_mem_print_kinds(sc);
	kfree(sc);
	return 0;
}

/*
 * Check the vmalloc rule on the running kernel: this module's own buffer
 * (a module caller) must stay out, and core-kernel VM_ALLOC pages held only
 * by vmalloc must qualify. Prints one result line at debug level.
 */
/* the last result, read back from the parameter: GKI drops pr_debug */
static char vm_selftest_result[240] = "not run";

static int vm_selftest_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE, "%s\n", vm_selftest_result);
}

static int vm_selftest_set(const char *val, const struct kernel_param *kp)
{
	static const struct { const char *sym; bool listed; } names[] = {
		{ "disksize_store [zram]", true }, { "disksize_store.cfi [zram]", true },
		{ "load_module", true }, { "f2fs_build_segment_manager.lto_priv.0", true },
		{ "vcalloc", false }, { "__vmalloc_array", false },
		{ "my_disksize_store", false }, { "disksize_storex [zram]", false },
		/* the right name from the wrong module */
		{ "disksize_store [vendor]", false }, { "disksize_store", false },
		{ "load_module [vendor]", false }, { "f2fs_build_segment_manager [vendor]", false },
		{ "disksize_store [zram", false }, { "disksize_store [zramx]", false },
	};
	unsigned long npfn, own_marked = 0, listed_pages = 0, handed = 0, other_marked = 0;
	unsigned int name_errors = 0;
	unsigned long *bits;
	struct full_mem_scan *sc;
	struct vmap_area *va;
	void *own, *own_array;

	if (!sysfs_streq(val, "1"))
		return -EINVAL;
	bits = full_mem_vm_alloc(&npfn);
	sc = kzalloc(sizeof(*sc), GFP_KERNEL);
	/* a module's area, directly and through the vcalloc() wrapper */
	own = vmalloc(4 * PAGE_SIZE);
	own_array = vcalloc(4, PAGE_SIZE);
	if (!bits || !sc || !own || !own_array) {
		vfree(own_array);
		vfree(own);
		kfree(sc);
		kvfree(bits);
		return -ENOMEM;
	}
	sc->vm_bits = bits;
	sc->vm_npfn = npfn;
	spin_lock(&vmap_area_lock);
	full_mem_vm_mark(bits, npfn);
	list_for_each_entry(va, &vmap_area_list, list) {
		struct vm_struct *vm = va->vm;
		bool listed;

		if (!vm || !(vm->flags & VM_ALLOC) || (vm->flags & VM_UNINITIALIZED) || !vm->pages)
			continue;
		listed = full_mem_vm_core((unsigned long)vm->caller);
		for (unsigned int i = 0; i < vm->nr_pages; i++) {
			unsigned long pfn = vm->pages[i] ? page_to_pfn(vm->pages[i]) : npfn;

			if (pfn >= npfn)
				continue;
			/* no page of an unlisted area may be marked */
			if (!listed) {
				if (test_bit(pfn, bits))
					other_marked++;
				continue;
			}
			listed_pages++;
			sc->buddy_left = 0;
			if (full_mem_classify(sc, pfn) == FM_VMALLOC)
				handed++;
		}
	}
	spin_unlock(&vmap_area_lock);
	for (unsigned int i = 0; i < 4; i++) {
		unsigned long pfn = vmalloc_to_pfn(own + i * PAGE_SIZE);
		unsigned long array_pfn = vmalloc_to_pfn(own_array + i * PAGE_SIZE);

		if (pfn < npfn && test_bit(pfn, bits))
			own_marked++;
		if (array_pfn < npfn && test_bit(array_pfn, bits))
			own_marked++;
	}
	/* the name matcher: module and compiler suffixes, but no prefix or longer name */
	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++)
		if (full_mem_vm_listed(names[i].sym) != names[i].listed)
			name_errors++;
	snprintf(vm_selftest_result, sizeof(vm_selftest_result),
		 "%s: own pages marked %lu of 8, unlisted pages marked %lu, name errors %u (want 0, 0, 0); listed pages %lu, handed %lu (want >0)",
		 !own_marked && !other_marked && !name_errors && handed ? "PASS" : "FAIL",
		 own_marked, other_marked, name_errors, listed_pages, handed);
	pr_debug("auxkexec: vm selftest %s\n", vm_selftest_result);
	vfree(own_array);
	vfree(own);
	kfree(sc);
	kvfree(bits);
	return 0;
}

static const struct kernel_param_ops vm_selftest_ops = {
	.set = vm_selftest_set,
	.get = vm_selftest_get,
};
module_param_cb(vm_selftest, &vm_selftest_ops, NULL, 0600);
MODULE_PARM_DESC(vm_selftest, "debug: write 1 to check which vmalloc pages the scan would hand over, read the result");

static const struct kernel_param_ops survey_ops = {
	.set = survey_set,
};
module_param_cb(survey, &survey_ops, NULL, 0200);
MODULE_PARM_DESC(survey, "debug: write 1 to print what the full-memory scan finds now");

/*
 * Drop the shutdown hooks named in skip_shutdown, so device_shutdown() leaves
 * those drivers' hardware as Android runs it. The platform bus calls a
 * driver's shutdown only when the hook is set.
 */
static void drop_shutdown_hooks(void)
{
	char *list;
	char *rest;
	char *name;

	if (!skip_shutdown || !*skip_shutdown)
		return;
	list = kstrdup(skip_shutdown, GFP_KERNEL);
	if (!list)
		return;
	rest = list;
	while ((name = strsep(&rest, ",")) != NULL) {
		struct device_driver *drv;

		if (!*name)
			continue;
		drv = driver_find(name, &platform_bus_type);
		if (!drv) {
			pr_emerg("auxkexec: no platform driver %s\n", name);
			continue;
		}
		to_platform_driver(drv)->shutdown = NULL;
		pr_emerg("auxkexec: %s shutdown hook dropped\n", name);
	}
	kfree(list);
}

#ifdef CONFIG_PCI
static void (*pci_shutdown_orig)(struct device *dev);

/*
 * pci_device_shutdown() stops a device's DMA only when kexec_in_progress,
 * which a kernel without kexec never sets: a PCIe WLAN card kept writing
 * received packets into freed pages after the jump. Do what it does on a
 * kexec, after each driver's own shutdown and before its bridge's.
 */
static void auxkexec_pci_shutdown(struct device *dev)
{
	struct pci_dev *pdev = to_pci_dev(dev);

	pci_shutdown_orig(dev);
	if (pdev->current_state <= PCI_D3hot)
		pci_clear_master(pdev);
}

static void stop_pci_dma_at_shutdown(void)
{
	pci_shutdown_orig = pci_bus_type.shutdown;
	if (pci_shutdown_orig)
		pci_bus_type.shutdown = auxkexec_pci_shutdown;
}
#else
static void stop_pci_dma_at_shutdown(void)
{
}
#endif

static int auxkexec_reboot(struct notifier_block *nb, unsigned long action, void *data)
{
	unsigned int self;

	if (action != SYS_RESTART || !data || !trigger || strcmp(data, trigger))
		return NOTIFY_DONE;
	mutex_lock(&auxkexec_lock);
	if (!armed) {
		mutex_unlock(&auxkexec_lock);
		pr_emerg("auxkexec: reboot,auxkexec without a loaded image; restarting\n");
		return NOTIFY_DONE;
	}
	pr_emerg("auxkexec: shutting Android down\n");
	drop_shutdown_hooks();
	stop_pci_dma_at_shutdown();
	/*
	 * kernel_kexec()'s order. Reboot notifiers run first thing in
	 * kernel_restart_prepare(), the last of them being this one: do the
	 * rest of it here, then what kernel_kexec() does after it.
	 */
	system_state = SYSTEM_RESTART;
	usermodehelper_disable();
	device_shutdown();
	migrate_to_reboot_cpu();
	syscore_shutdown();
	/*
	 * Android is shut down past this point: returning would run
	 * device_shutdown() and syscore_shutdown() a second time. Any failure
	 * from here restarts at once instead.
	 */
	if (fail_after_shutdown)
		restart_now("fail_after_shutdown set");
	/*
	 * migrate_to_reboot_cpu() disabled CPU hotplug; as kernel_kexec(),
	 * enable it, then take the other CPUs down under the CPU maps lock as
	 * machine_shutdown() does. That leaves hotplug disabled again, so none
	 * comes back up.
	 */
	cpu_hotplug_enable();
	self = raw_smp_processor_id();
	smp_shutdown_nonboot_cpus(self);
	/* AuxOS starts only on a CPU whose MPIDR Aff0 is 0 */
	if (num_online_cpus() != 1 || !cpu_online(self) || self != 0 ||
	    MPIDR_AFFINITY_LEVEL(read_cpuid_mpidr(), 0) != 0)
		restart_now("not left alone on CPU 0");
	if (check_destinations())
		restart_now("a destination is no longer ours");
	if (!retire_its())
		restart_now("an ITS did not go quiescent");
	local_irq_disable();
	local_daif_mask();
	/* nothing on this CPU can change a page's state while it is classified */
	if (full_mem && full_mem_rewrite())
		restart_now("the full memory map could not be written");
	pr_emerg("auxkexec: entering AuxOS at %#llx, tree %#llx\n", entry_addr, dtb_addr);
	jump();
}

static struct notifier_block auxkexec_nb = {
	.notifier_call = auxkexec_reboot,
	.priority = INT_MIN,	/* after every other reboot notifier */
};

/* Closing the file a plan came through before arming drops that plan. */
static int auxkexec_release(struct inode *inode, struct file *file)
{
	mutex_lock(&auxkexec_lock);
	if (!armed && plan_owner == file)
		free_all();
	mutex_unlock(&auxkexec_lock);
	return 0;
}

static const struct file_operations auxkexec_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = auxkexec_ioctl,
	.release = auxkexec_release,
};

static struct miscdevice auxkexec_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "auxkexec",
	.fops = &auxkexec_fops,
	.mode = 0600,
};

static int __init auxkexec_init(void)
{
	int r = misc_register(&auxkexec_misc);

	if (r)
		return r;
	r = register_reboot_notifier(&auxkexec_nb);
	if (r) {
		misc_deregister(&auxkexec_misc);
		return r;
	}
	pr_info("auxkexec: ready, trampoline %zu bytes\n",
		(size_t)(auxkexec_tramp_end - auxkexec_tramp));
	if (skip_shutdown && *skip_shutdown)
		pr_warn("auxkexec: debug: the jump skips the shutdown hooks of %s\n",
			skip_shutdown);
	return 0;
}

static void __exit auxkexec_exit(void)
{
	unregister_reboot_notifier(&auxkexec_nb);
	misc_deregister(&auxkexec_misc);
	mutex_lock(&auxkexec_lock);
	free_all();
	mutex_unlock(&auxkexec_lock);
}

module_init(auxkexec_init);
module_exit(auxkexec_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Boot AuxOS from a running Android");
