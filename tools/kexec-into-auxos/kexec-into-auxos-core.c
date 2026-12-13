// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos: boot AuxOS from a running Android, RAM only.
 *
 * Built out of tree against the running GKI branch and loaded with KernelSU's
 * `ksud insmod`, which resolves every symbol through kallsyms; the module
 * calls several functions GKI does not export. See
 * docs/design/kexec-into-auxos.md.
 *
 * The loader hands the AuxOS Image, its initramfs and the device tree over
 * the kexec-auxos generic netlink family, then arms it. On
 * `reboot,kexec-into-auxos` the reboot notifier shuts Android down as kexec
 * does, powers the other CPUs off through PSCI and jumps to a trampoline
 * that turns the MMU off, copies the pages to their destinations and enters
 * the Image.
 */
#include <linux/crc32.h>
#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/list.h>
#include <linux/memblock.h>
#include <linux/file.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netlink.h>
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
#include <net/genetlink.h>
#include <net/sock.h>
#include <linux/kallsyms.h>
#include <linux/bitmap.h>
#include <asm/cacheflush.h>
#include <asm/cputype.h>
#include <asm/daifflags.h>
#include <asm/memory.h>
#include <asm/pgtable-hwdef.h>
#include <linux/pgtable.h>
#include <asm/sections.h>
#include <asm/sysreg.h>
#include <asm/tlbflush.h>
#include "kexec-into-auxos.h"
#include "kexec-into-auxos-classify.h"

/* Not exported by GKI; ksud resolves them through kallsyms. */
extern void migrate_to_reboot_cpu(void);
extern void device_shutdown(void);
extern void dcache_clean_inval_poc(unsigned long start, unsigned long end);
extern bool memblock_is_region_memory(phys_addr_t base, phys_addr_t size);
extern void emergency_restart(void);
extern void drain_local_pages(struct zone *zone);

/* The trampoline, position independent, from kexec-into-auxos-tramp.S. */
extern const char kexec_into_auxos_tramp[], kexec_into_auxos_tramp_end[];

/* One copy: a 4K page from src to dst. dst 0 ends the list, dst 1 chains to src. */
struct kexec_into_auxos_entry {
	u64 dst;
	u64 src;
};
#define ENTRIES_PER_PAGE (PAGE_SIZE / sizeof(struct kexec_into_auxos_entry))
#define ENTRY_END 0
#define ENTRY_NEXT 1

struct kexec_into_auxos_range {
	u64 start, end;		/* destination, [start, end) */
	bool filled;
};

static DEFINE_MUTEX(kexec_into_auxos_lock);
static struct kexec_into_auxos_range ranges[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
static unsigned int range_count;
static LIST_HEAD(owned_pages);		/* every page this module holds */
static struct page *list_head_page, *list_cur_page;
static unsigned int list_cur_index;
static struct page *tramp_page, *pgd_page, *empty_pgd_page, *zero_page_src;
static u64 entry_addr, dtb_addr;
static bool armed;
/*
 * KEXEC_INTO_AUXOS_PLAN_LATE: each range's stand-in start until the jump
 * places it, and the stand-in addresses of the staged tree's initramfs
 * property values (0: no initramfs). Stand-ins lie above every physical
 * address, one range per stride.
 */
#define LATE_BASE (1ULL << 56)
#define LATE_STRIDE (1ULL << 44)
static bool late;
static u64 late_start[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
static u64 late_initrd_start, late_initrd_end;
/*
 * The socket a plan was declared through, held so the pointer cannot name
 * another socket while it owns the plan, and its netlink port, which the
 * release notifier gives; NULL and 0: none.
 */
static struct sock *plan_owner;
static u32 plan_owner_portid;

/*
 * KEXEC_INTO_AUXOS_PLAN_FULL_MEM: where the tree's /memory reg lands, and
 * its runs.
 */
struct kexec_into_auxos_run {
	u64 start, end;
};
static bool full_mem;
/* the new tree's reservations, from the plan: what AuxOS keeps reserved */
static struct kexec_into_auxos_run full_mem_avoid[KEXEC_INTO_AUXOS_MAX_AVOID];
static unsigned int full_mem_avoid_n;
/*
 * What the running kernel keeps under /reserved-memory, static or dynamic:
 * a carve-out the new tree leaves out (a dump region, say) is still not
 * the kernel's own. Taken when the plan is set, since the jump cannot walk
 * the tree; past the table no reserved page is handed over at all.
 */
#define FULL_MEM_MAX_LIVE 256
static struct kexec_into_auxos_run full_mem_live[FULL_MEM_MAX_LIVE];
static unsigned int full_mem_live_n;
static bool full_mem_live_full;
/* one bit per pfn below max_pfn: a page behind a vmalloc area (full_mem_vm_mark()) */
static unsigned long *full_mem_vm_bits;
static unsigned long full_mem_vm_npfn;
static unsigned long *full_mem_vm_alloc(unsigned long *npfn);
/* the same, for the pages behind the struct page array (full_mem_own_mark()) */
static unsigned long *full_mem_own_bits;
/*
 * The hotplug bitmap: a bit for every usable page, by System RAM range; the
 * pages the /memory reg keeps are cleared before it is written over its
 * staged data (kexec-into-auxos.h).
 */
static u8 *full_mem_bitmap;
static u64 full_mem_bitmap_reg;	/* destination address of its data */
static u32 full_mem_bitmap_len;
static struct {
	unsigned long start_pfn, end_pfn;
	u64 first_bit;
} bitmap_range[AUXKEXEC_BITMAP_RANGES];
static unsigned int bitmap_ranges;
static u64 bitmap_bits;		/* bits the ranges take */
static u64 bitmap_lost;		/* usable bytes past the room */

static char *trigger = "kexec-into-auxos";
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
struct kexec_into_auxos_claim {
	unsigned long pfn, nr;
};
#define MAX_CLAIMS (64 + KEXEC_INTO_AUXOS_MAX_RAM)
static struct kexec_into_auxos_claim claims[MAX_CLAIMS];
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
	if (plan_owner)
		sock_put(plan_owner);
	plan_owner = NULL;
	WRITE_ONCE(plan_owner_portid, 0);
	kvfree(full_mem_bitmap);
	full_mem_bitmap = NULL;
	kvfree(full_mem_vm_bits);
	full_mem_vm_bits = NULL;
	kvfree(full_mem_own_bits);
	full_mem_own_bits = NULL;
	full_mem_vm_npfn = 0;
	full_mem = false;
	full_mem_bitmap_reg = 0;
	full_mem_bitmap_len = 0;
	full_mem_avoid_n = 0;
	late = false;
	late_initrd_start = 0;
	late_initrd_end = 0;
}

static struct kexec_into_auxos_entry *list_slot(void)
{
	struct kexec_into_auxos_entry *slots;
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
		slots[list_cur_index] = (struct kexec_into_auxos_entry){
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
	full_mem_live[full_mem_live_n++] = (struct kexec_into_auxos_run){ start, end };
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
static bool overlaps_avoid(const struct kexec_into_auxos_plan *plan, u64 start, u64 end)
{
	for (unsigned int i = 0; i < plan->avoid_count; i++)
		if (overlaps(start, end, plan->avoid[i].start, plan->avoid[i].end))
			return true;
	return false;
}

/*
 * The order of a free block's head (PageBuddy), or -1. Upstream keeps the
 * order alone in page_private; some vendor kernels (piano's 6.6) add the
 * free list's migratetype above bit 16.
 */
static int buddy_head_order(struct page *page)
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
static int place_auto(const struct kexec_into_auxos_plan *plan, u64 len, u64 *dest)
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
static int claim_ram(struct kexec_into_auxos_plan *plan)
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
 * Every destination is declared before any page is allocated; those given
 * as KEXEC_INTO_AUXOS_DEST_AUTO are placed and claimed here, and their
 * addresses returned in the plan.
 */
static int set_plan(struct kexec_into_auxos_plan *plan)
{
	if (armed || range_count || !list_empty(&owned_pages))
		return -EBUSY;
	if (!plan->count || plan->count > KEXEC_INTO_AUXOS_MAX_SEGMENTS ||
	    plan->avoid_count > KEXEC_INTO_AUXOS_MAX_AVOID)
		return -EINVAL;
	/* the full map is found at the jump; claims would only shrink it */
	if (plan->flags & ~(KEXEC_INTO_AUXOS_PLAN_FULL_MEM | KEXEC_INTO_AUXOS_PLAN_LATE) ||
	    (plan->flags & KEXEC_INTO_AUXOS_PLAN_FULL_MEM && plan->ram_want))
		return -EINVAL;
	/* the jump places only what it also maps around */
	if (plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE &&
	    !(plan->flags & KEXEC_INTO_AUXOS_PLAN_FULL_MEM))
		return -EINVAL;
	full_mem = plan->flags & KEXEC_INTO_AUXOS_PLAN_FULL_MEM;
	late = plan->flags & KEXEC_INTO_AUXOS_PLAN_LATE;
	full_mem_avoid_n = full_mem ? plan->avoid_count : 0;
	for (unsigned int i = 0; i < full_mem_avoid_n; i++)
		full_mem_avoid[i] = (struct kexec_into_auxos_run){ plan->avoid[i].start, plan->avoid[i].end };
	if (full_mem)
		full_mem_collect_live();
	if (late) {
		for (unsigned int i = 0; i < plan->count; i++) {
			u64 len = plan->range[i].len;

			if (plan->range[i].dest != KEXEC_INTO_AUXOS_DEST_AUTO ||
			    !len || PAGE_ALIGN(len) < len || PAGE_ALIGN(len) > LATE_STRIDE)
				return -EINVAL;
			late_start[i] = LATE_BASE + i * LATE_STRIDE;
			ranges[i] = (struct kexec_into_auxos_range){
				.start = late_start[i], .end = late_start[i] + PAGE_ALIGN(len),
			};
			plan->range[i].dest = late_start[i];
			range_count = i + 1;
		}
		return 0;
	}
	for (unsigned int i = 0; i < plan->count; i++) {
		u64 dest = plan->range[i].dest, len = plan->range[i].len;

		if (dest == KEXEC_INTO_AUXOS_DEST_AUTO) {
			if (!len || PAGE_ALIGN(len) < len)
				return -EINVAL;
			ranges[i] = (struct kexec_into_auxos_range){ 0, 0 };	/* placed below */
			range_count = i + 1;
			continue;
		}
		if (!len || PAGE_ALIGN(len) < len || !PAGE_ALIGNED(dest) ||
		    dest + PAGE_ALIGN(len) < dest)
			return -EINVAL;
		if (!memblock_is_region_memory(dest, PAGE_ALIGN(len)))
			return -ERANGE;
		for (unsigned int j = 0; j < i; j++)
			if (overlaps(dest, dest + PAGE_ALIGN(len), ranges[j].start, ranges[j].end))
				return -EINVAL;
		ranges[i] = (struct kexec_into_auxos_range){
			.start = dest, .end = dest + PAGE_ALIGN(len),
		};
		range_count = i + 1;
	}
	for (unsigned int i = 0; i < plan->count; i++) {
		u64 len = PAGE_ALIGN(plan->range[i].len), dest;
		int r;

		if (plan->range[i].dest != KEXEC_INTO_AUXOS_DEST_AUTO)
			continue;
		r = place_auto(plan, len, &dest);
		if (r) {
			pr_err("kexec-into-auxos: no free run of %#llx bytes to place a destination in\n", len);
			return r;
		}
		plan->range[i].dest = dest;
		ranges[i] = (struct kexec_into_auxos_range){ .start = dest, .end = dest + len };
	}
	if (plan->ram_want)
		return claim_ram(plan);
	return 0;
}

/*
 * Read len bytes of src from *pos into buf; a file shorter than that is
 * refused.
 */
static int read_exact(struct file *src, loff_t *pos, void *buf, size_t len)
{
	while (len) {
		ssize_t n = kernel_read(src, buf, len, pos);

		if (n < 0)
			return n;
		if (!n)
			return -EINVAL;
		buf += n;
		len -= n;
	}
	return 0;
}

/*
 * Copy one declared destination's bytes, read from src at offset 0, into
 * safe pages, once. The rest of the destination (an Image's BSS and other
 * tail past the file) is copied from a zero page: nothing of Android's is
 * left in it.
 */
static int add_segment(const struct kexec_into_auxos_segment *seg, struct file *src)
{
	u64 len = seg->len, done = 0;
	loff_t pos = 0;
	struct kexec_into_auxos_range *range = NULL;

	if (armed)
		return -EBUSY;
	for (unsigned int i = 0; i < range_count; i++)
		if (ranges[i].start == seg->dest)
			range = &ranges[i];
	if (!range || range->filled || !len || PAGE_ALIGN(len) < len ||
	    PAGE_ALIGN(len) > range->end - range->start)
		return -EINVAL;
	if (seg->bitmap_len && (!full_mem || full_mem_bitmap_len ||
	    seg->bitmap_len > AUXKEXEC_BITMAP_BYTES || seg->bitmap_len < AUXKEXEC_BITMAP_HEADER ||
	    seg->bitmap_reg & 3 || seg->bitmap_reg > len || len - seg->bitmap_reg < seg->bitmap_len))
		return -EINVAL;
	if (seg->bitmap_len) {
		full_mem_bitmap_reg = seg->dest + seg->bitmap_reg;
		full_mem_bitmap_len = seg->bitmap_len;
	if ((seg->initrd_start || seg->initrd_end) &&
	    (!late || late_initrd_start || !seg->initrd_start || !seg->initrd_end ||
	     seg->initrd_start > len || len - seg->initrd_start < 8 ||
	     seg->initrd_end > len || len - seg->initrd_end < 8))
		return -EINVAL;
	if (seg->initrd_start) {
		late_initrd_start = seg->dest + seg->initrd_start;
		late_initrd_end = seg->dest + seg->initrd_end;
	}
	}
	range->filled = true;
	while (done < len) {
		struct kexec_into_auxos_entry *slot;
		struct page *page = alloc_safe_page();
		size_t chunk = min_t(u64, PAGE_SIZE, len - done);
		int r;

		if (!page)
			return -ENOMEM;
		r = read_exact(src, &pos, page_address(page), chunk);
		if (r)
			return r;
		slot = list_slot();
		if (!slot)
			return -ENOMEM;
		*slot = (struct kexec_into_auxos_entry){
			.dst = seg->dest + done, .src = page_to_phys(page),
		};
		done += chunk;
	}
	for (u64 pa = seg->dest + PAGE_ALIGN(len); pa < range->end; pa += PAGE_SIZE) {
		struct kexec_into_auxos_entry *slot;

		if (!zero_page_src && !(zero_page_src = alloc_safe_page()))
			return -ENOMEM;
		slot = list_slot();
		if (!slot)
			return -ENOMEM;
		*slot = (struct kexec_into_auxos_entry){ .dst = pa, .src = page_to_phys(zero_page_src) };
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
static struct kexec_into_auxos_claim boot_blocks[2];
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

static int check_destinations(void)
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
static int claim_destinations(void)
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

/*
 * The trampoline page, a level-1 identity table for its 1 GB block, and an
 * empty table that holds TTBR0 while TCR changes.
 */
static int prepare_jump(void)
{
	size_t len = kexec_into_auxos_tramp_end - kexec_into_auxos_tramp;
	struct kexec_into_auxos_entry *end;
	u64 *pgd, pa;

	if (len > PAGE_SIZE)
		return -E2BIG;
	tramp_page = alloc_safe_page();
	pgd_page = alloc_safe_page();
	empty_pgd_page = alloc_safe_page();
	end = list_slot();
	if (!tramp_page || !pgd_page || !empty_pgd_page || !end)
		return -ENOMEM;
	*end = (struct kexec_into_auxos_entry){ .dst = ENTRY_END };
	memcpy(page_address(tramp_page), kexec_into_auxos_tramp, len);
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
static int lookup_reserved(struct kexec_into_auxos_reserved *req)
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

static int do_arm(const struct kexec_into_auxos_arm *req)
{
	int r = 0;

	if (armed || !list_head_page || !addr_in_ranges(req->entry) ||
	    !addr_in_ranges(req->dtb) || req->dtb & 7)
		return -EINVAL;
	for (unsigned int i = 0; i < range_count; i++)
		if (!ranges[i].filled)
			r = -ENODATA;
	if (!r && full_mem) {
		/* the unusable-memory bitmap must lie in the tree the jump hands over */
		bool bitmap_in_tree = false;

		for (unsigned int i = 0; i < range_count; i++) {
			if (req->dtb < ranges[i].start || req->dtb >= ranges[i].end)
				continue;
			if (full_mem_bitmap_reg >= req->dtb &&
			    full_mem_bitmap_reg + full_mem_bitmap_len <= ranges[i].end)
				bitmap_in_tree = true;
		}
		if (!full_mem_bitmap_len || !bitmap_in_tree)
			r = -EINVAL;
		else if (!(full_mem_bitmap = kvzalloc(full_mem_bitmap_len, GFP_KERNEL)))
			r = -ENOMEM;
		/* without them vmalloc and memmap pages only stay out of the map */
		else if ((full_mem_vm_bits = full_mem_vm_alloc(&full_mem_vm_npfn)))
			full_mem_own_bits = full_mem_vm_alloc(&full_mem_vm_npfn);
	}
	if (!r) {
		find_boot_blocks();
		r = claim_destinations();
	}
	if (!r)
		r = check_destinations();
	if (r)
		return r;
	r = prepare_jump();
	if (r)
		return r;
	entry_addr = req->entry;
	dtb_addr = req->dtb;
	armed = true;
	pr_info("kexec-into-auxos: armed: %u segments, entry %#llx, tree %#llx, trampoline %pa\n",
		range_count, entry_addr, dtb_addr, &(phys_addr_t){page_to_phys(tramp_page)});
	for (unsigned int i = 0; i < range_count; i++)
		pr_debug("kexec-into-auxos:   [%#llx, %#llx)\n", ranges[i].start, ranges[i].end);
	return 0;
}

static struct genl_family kexec_into_auxos_genl;

static const struct nla_policy range_policy[KEXEC_INTO_AUXOS_RANGE_MAX + 1] = {
	[KEXEC_INTO_AUXOS_RANGE_START] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_RANGE_LEN] = { .type = NLA_U64 },
};

static const struct nla_policy attr_policy[KEXEC_INTO_AUXOS_A_MAX + 1] = {
	[KEXEC_INTO_AUXOS_A_DEST] = NLA_POLICY_NESTED(range_policy),
	[KEXEC_INTO_AUXOS_A_AVOID] = NLA_POLICY_NESTED(range_policy),
	[KEXEC_INTO_AUXOS_A_RAM_WANT] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_FLAGS] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_RAM] = { .type = NLA_REJECT },
	[KEXEC_INTO_AUXOS_A_FD] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_LEN] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_ADDR] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_BITMAP_REG] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_BITMAP_LEN] = { .type = NLA_U32 },
	[KEXEC_INTO_AUXOS_A_ENTRY] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_DTB] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_NAME] = { .type = NLA_NUL_STRING, .len = 63 },
	[KEXEC_INTO_AUXOS_A_STATE] = { .type = NLA_REJECT },
	[KEXEC_INTO_AUXOS_A_INITRD_START] = { .type = NLA_U64 },
	[KEXEC_INTO_AUXOS_A_INITRD_END] = { .type = NLA_U64 },
};

static u64 attr_u64(struct genl_info *info, int attr)
{
	return info->attrs[attr] ? nla_get_u64(info->attrs[attr]) : 0;
}

static u32 attr_u32(struct genl_info *info, int attr)
{
	return info->attrs[attr] ? nla_get_u32(info->attrs[attr]) : 0;
}

/* A RANGE nest: LEN is required, START is optional (*has_start says). */
static int parse_range(const struct nlattr *nla, u64 *start, u64 *len, bool *has_start)
{
	struct nlattr *tb[KEXEC_INTO_AUXOS_RANGE_MAX + 1];
	int r = nla_parse_nested(tb, KEXEC_INTO_AUXOS_RANGE_MAX, nla, range_policy, NULL);

	if (r)
		return r;
	if (!tb[KEXEC_INTO_AUXOS_RANGE_LEN])
		return -EINVAL;
	*len = nla_get_u64(tb[KEXEC_INTO_AUXOS_RANGE_LEN]);
	*has_start = tb[KEXEC_INTO_AUXOS_RANGE_START];
	*start = *has_start ? nla_get_u64(tb[KEXEC_INTO_AUXOS_RANGE_START]) : 0;
	return 0;
}

static int put_range(struct sk_buff *msg, int attr, u64 start, u64 len)
{
	struct nlattr *nest = nla_nest_start(msg, attr);

	if (!nest ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_RANGE_START, start, KEXEC_INTO_AUXOS_RANGE_PAD) ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_RANGE_LEN, len, KEXEC_INTO_AUXOS_RANGE_PAD))
		return -EMSGSIZE;
	nla_nest_end(msg, nest);
	return 0;
}

/* The repeated DEST and AVOID nests of a CMD_PLAN, in order. */
static int parse_plan(struct genl_info *info, struct kexec_into_auxos_plan *plan)
{
	const struct nlattr *nla;
	int rem;

	plan->ram_want = attr_u64(info, KEXEC_INTO_AUXOS_A_RAM_WANT);
	plan->flags = attr_u32(info, KEXEC_INTO_AUXOS_A_FLAGS);
	nlmsg_for_each_attr(nla, info->nlhdr, GENL_HDRLEN, rem) {
		u64 start, len;
		bool has_start;
		int r;

		if (nla_type(nla) != KEXEC_INTO_AUXOS_A_DEST &&
		    nla_type(nla) != KEXEC_INTO_AUXOS_A_AVOID)
			continue;
		r = parse_range(nla, &start, &len, &has_start);
		if (r)
			return r;
		if (nla_type(nla) == KEXEC_INTO_AUXOS_A_DEST) {
			if (plan->count == KEXEC_INTO_AUXOS_MAX_SEGMENTS)
				return -EINVAL;
			plan->range[plan->count].dest = has_start ? start : KEXEC_INTO_AUXOS_DEST_AUTO;
			plan->range[plan->count].len = len;
			plan->count++;
			continue;
		}
		if (!has_start || plan->avoid_count == KEXEC_INTO_AUXOS_MAX_AVOID ||
		    start + len < start)
			return -EINVAL;
		plan->avoid[plan->avoid_count].start = start;
		plan->avoid[plan->avoid_count].end = start + len;
		plan->avoid_count++;
	}
	return 0;
}

static int plan_reply(struct genl_info *info, const struct kexec_into_auxos_plan *plan)
{
	struct sk_buff *msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	void *hdr;

	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_PLAN);
	if (!hdr)
		goto too_big;
	for (unsigned int i = 0; i < plan->count; i++)
		if (put_range(msg, KEXEC_INTO_AUXOS_A_DEST, plan->range[i].dest, plan->range[i].len))
			goto too_big;
	for (unsigned int i = 0; i < plan->ram_count; i++)
		if (put_range(msg, KEXEC_INTO_AUXOS_A_RAM, plan->ram[i].start,
			      plan->ram[i].end - plan->ram[i].start))
			goto too_big;
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
too_big:
	nlmsg_free(msg);
	return -EMSGSIZE;
}

/*
 * A failed step leaves nothing half built, but only the plan's own socket
 * (or a PLAN that found none) may tear it down: another sender's bad
 * request must not free someone else's plan. Called with the lock held.
 */
static int finish(int r, u8 cmd, struct sock *sender)
{
	if (r && !armed && (plan_owner == sender || (cmd == KEXEC_INTO_AUXOS_CMD_PLAN && !plan_owner)))
		free_all();
	mutex_unlock(&kexec_into_auxos_lock);
	return r;
}

static int genl_plan(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_plan *plan = kzalloc(sizeof(*plan), GFP_KERNEL);
	int r;

	if (!plan)
		return -ENOMEM;
	r = parse_plan(info, plan);
	if (r) {
		kfree(plan);
		return r;
	}
	mutex_lock(&kexec_into_auxos_lock);
	r = set_plan(plan);
	if (!r) {
		sock_hold(NETLINK_CB(skb).sk);
		plan_owner = NETLINK_CB(skb).sk;
		WRITE_ONCE(plan_owner_portid, info->snd_portid);
		r = plan_reply(info, plan);
	}
	kfree(plan);
	return finish(r, KEXEC_INTO_AUXOS_CMD_PLAN, NETLINK_CB(skb).sk);
}

static int genl_segment(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_segment seg = {
		.len = attr_u64(info, KEXEC_INTO_AUXOS_A_LEN),
		.dest = attr_u64(info, KEXEC_INTO_AUXOS_A_ADDR),
		.bitmap_reg = attr_u64(info, KEXEC_INTO_AUXOS_A_BITMAP_REG),
		.bitmap_len = attr_u32(info, KEXEC_INTO_AUXOS_A_BITMAP_LEN),
		.initrd_start = attr_u64(info, KEXEC_INTO_AUXOS_A_INITRD_START),
		.initrd_end = attr_u64(info, KEXEC_INTO_AUXOS_A_INITRD_END),
	};
	struct file *src;
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_FD] || !info->attrs[KEXEC_INTO_AUXOS_A_LEN] ||
	    !info->attrs[KEXEC_INTO_AUXOS_A_ADDR])
		return -EINVAL;
	src = fget(nla_get_u32(info->attrs[KEXEC_INTO_AUXOS_A_FD]));
	if (!src)
		return -EBADF;
	/*
	 * Only a regular file (a memfd is one): a pipe, socket or device could
	 * block the read forever with the lock held. kernel_read() warns on a
	 * file that cannot be read this way.
	 */
	if (!S_ISREG(file_inode(src)->i_mode) ||
	    !(src->f_mode & FMODE_READ) || !(src->f_mode & FMODE_CAN_READ) ||
	    !src->f_op->read_iter || src->f_op->read) {
		fput(src);
		return -EBADF;
	}
	mutex_lock(&kexec_into_auxos_lock);
	if (!plan_owner || plan_owner != NETLINK_CB(skb).sk)
		r = -EPERM;
	else
		r = add_segment(&seg, src);
	fput(src);
	return finish(r, KEXEC_INTO_AUXOS_CMD_SEGMENT, NETLINK_CB(skb).sk);
}

static int genl_arm(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_arm req = {
		.entry = attr_u64(info, KEXEC_INTO_AUXOS_A_ENTRY),
		.dtb = attr_u64(info, KEXEC_INTO_AUXOS_A_DTB),
	};
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_ENTRY] || !info->attrs[KEXEC_INTO_AUXOS_A_DTB])
		return -EINVAL;
	mutex_lock(&kexec_into_auxos_lock);
	if (!plan_owner || plan_owner != NETLINK_CB(skb).sk)
		r = -EPERM;
	else
		r = do_arm(&req);
	return finish(r, KEXEC_INTO_AUXOS_CMD_ARM, NETLINK_CB(skb).sk);
}

static int genl_disarm(struct sk_buff *skb, struct genl_info *info)
{
	mutex_lock(&kexec_into_auxos_lock);
	free_all();
	pr_info("kexec-into-auxos: disarmed\n");
	mutex_unlock(&kexec_into_auxos_lock);
	return 0;
}

static int genl_reserved(struct sk_buff *skb, struct genl_info *info)
{
	struct kexec_into_auxos_reserved rsv = { 0 };
	struct sk_buff *msg;
	void *hdr;
	int r;

	if (!info->attrs[KEXEC_INTO_AUXOS_A_NAME])
		return -EINVAL;
	nla_strscpy(rsv.name, info->attrs[KEXEC_INTO_AUXOS_A_NAME], sizeof(rsv.name));
	r = lookup_reserved(&rsv);
	if (r)
		return r;
	msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_RESERVED);
	if (!hdr ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_A_ADDR, rsv.base, KEXEC_INTO_AUXOS_A_PAD) ||
	    nla_put_u64_64bit(msg, KEXEC_INTO_AUXOS_A_LEN, rsv.size, KEXEC_INTO_AUXOS_A_PAD)) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
}

static int genl_get(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *msg = genlmsg_new(NLMSG_DEFAULT_SIZE, GFP_KERNEL);
	u32 state;
	void *hdr;

	if (!msg)
		return -ENOMEM;
	mutex_lock(&kexec_into_auxos_lock);
	if (armed)
		state = KEXEC_INTO_AUXOS_STATE_ARMED;
	else if (range_count || !list_empty(&owned_pages))
		state = KEXEC_INTO_AUXOS_STATE_PLANNED;
	else
		state = KEXEC_INTO_AUXOS_STATE_IDLE;
	mutex_unlock(&kexec_into_auxos_lock);
	hdr = genlmsg_put_reply(msg, info, &kexec_into_auxos_genl, 0, KEXEC_INTO_AUXOS_CMD_GET);
	if (!hdr || nla_put_u32(msg, KEXEC_INTO_AUXOS_A_STATE, state)) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}
	genlmsg_end(msg, hdr);
	return genlmsg_reply(msg, info);
}

/* the family is init_net only; a passed socket must not leak the map */
static int genl_pre_doit(const struct genl_split_ops *ops, struct sk_buff *skb,
			 struct genl_info *info)
{
	return netlink_capable(skb, CAP_SYS_ADMIN) ? 0 : -EPERM;
}

static const struct genl_small_ops kexec_into_auxos_genl_ops[] = {
	{ .cmd = KEXEC_INTO_AUXOS_CMD_PLAN, .doit = genl_plan },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_SEGMENT, .doit = genl_segment },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_ARM, .doit = genl_arm },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_DISARM, .doit = genl_disarm },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_RESERVED, .doit = genl_reserved },
	{ .cmd = KEXEC_INTO_AUXOS_CMD_GET, .doit = genl_get },
};

/*
 * parallel_ops: a segment reads tens of MiB while the module's own lock is
 * held; the global genetlink lock must not be held across that.
 */
static struct genl_family kexec_into_auxos_genl = {
	.name = KEXEC_INTO_AUXOS_GENL_NAME,
	.version = KEXEC_INTO_AUXOS_GENL_VERSION,
	.maxattr = KEXEC_INTO_AUXOS_A_MAX,
	.policy = attr_policy,
	.parallel_ops = true,
	.pre_doit = genl_pre_doit,
	.small_ops = kexec_into_auxos_genl_ops,
	.n_small_ops = ARRAY_SIZE(kexec_into_auxos_genl_ops),
	.resv_start_op = KEXEC_INTO_AUXOS_CMD_PLAN,
	.module = THIS_MODULE,
};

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
	pr_emerg("kexec-into-auxos: %s; emergency restart\n", why);
	emergency_restart();
	for (;;)
		cpu_relax();
}

/*
 * KEXEC_INTO_AUXOS_PLAN_FULL_MEM. On Gunyah, pages Android assigned to TZ or
 * lent to another VM (secure heaps, mem-buf, guest memory pinned by a VMM)
 * leave its stage 2, and AuxOS's first clear of one is a fatal SEA. Nothing
 * marks all of them, so take a page only when its state shows this CPU used
 * it as ordinary memory and no device can still reach it: free in the buddy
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
	FM_FREE, FM_FILE, FM_ANON, FM_SLAB, FM_TABLE, FM_KERNEL, FM_VMALLOC, FM_SHMEM, FM_FENCED, FM_OTHER,
	FM_KINDS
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

/*
 * The physical page behind a kernel virtual address, by walking the kernel's
 * tables: the struct page array lives in vmemmap, which no __pa() covers.
 * *len is how far the leaf goes on from va.
 */
static bool full_mem_kva_phys(unsigned long va, phys_addr_t *pa, unsigned long *len)
{
	pgd_t *pgd = pgd_offset_k(va);
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;
	pte_t *pte;

	if (pgd_none(READ_ONCE(*pgd)))
		return false;
	p4d = p4d_offset(pgd, va);
	if (p4d_none(READ_ONCE(*p4d)))
		return false;
	pud = pud_offset(p4d, va);
	if (pud_none(READ_ONCE(*pud)))
		return false;
	if (pud_leaf(READ_ONCE(*pud))) {
		*pa = __pud_to_phys(READ_ONCE(*pud)) + (va & ~PUD_MASK);
		*len = PUD_SIZE - (va & ~PUD_MASK);
		return true;
	}
	pmd = pmd_offset(pud, va);
	if (pmd_none(READ_ONCE(*pmd)))
		return false;
	if (pmd_leaf(READ_ONCE(*pmd))) {
		*pa = __pmd_to_phys(READ_ONCE(*pmd)) + (va & ~PMD_MASK);
		*len = PMD_SIZE - (va & ~PMD_MASK);
		return true;
	}
	pte = pte_offset_kernel(pmd, va);
	if (!pte_present(READ_ONCE(*pte)))
		return false;
	*pa = __pte_to_phys(READ_ONCE(*pte)) + (va & ~PAGE_MASK);
	*len = PAGE_SIZE - (va & ~PAGE_MASK);
	return true;
}

/*
 * Mark the pages behind the struct pages of every System RAM pfn: memblock
 * gave them to the running kernel, which keeps nothing else there.
 */
static int full_mem_own_range(unsigned long start_pfn, unsigned long nr, void *arg)
{
	unsigned long *bits = arg;
	unsigned long va = (unsigned long)pfn_to_page(start_pfn) & PAGE_MASK;
	unsigned long end = PAGE_ALIGN((unsigned long)pfn_to_page(start_pfn + nr - 1) + sizeof(struct page));

	while (va < end) {
		phys_addr_t pa;
		unsigned long len, pfn;

		if (!full_mem_kva_phys(va, &pa, &len)) {
			va += PAGE_SIZE;
			continue;
		}
		len = min(len, end - va);
		for (pfn = PHYS_PFN(pa); pfn < PHYS_PFN(pa + len); pfn++)
			if (pfn < full_mem_vm_npfn)
				__set_bit(pfn, bits);
		va += len;
	}
	return 0;
}

static void full_mem_own_mark(unsigned long *bits)
{
	bitmap_zero(bits, full_mem_vm_npfn);
	walk_system_ram_range(0, PHYS_PFN(1ULL << 40), bits, full_mem_own_range);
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

struct full_mem_scan {
	unsigned long buddy_left;	/* tail pages of the free block just seen */
	unsigned long next_pfn;
	u64 ram, usable;
	const unsigned long *vm_bits;	/* full_mem_vm_mark()'s, or NULL */
	unsigned long vm_npfn;
	const unsigned long *own_bits;	/* full_mem_own_mark()'s, or NULL */
	u64 pages[FM_KINDS];
	u64 cma_pages;		/* pages that qualify inside CMA pageblocks */
	u64 fine_pages;		/* pages that qualify, page by page */
	/* what the pages left out are: no struct page, reserved, shmem, other LRU, kernel */
	u64 other[5];
	/* the kernel ones by shape: compound, user-mapped, with a mapping, movable, one ref, more refs */
	u64 kern[6];
};

enum { FM_OTHER_INVALID, FM_OTHER_RESERVED, FM_OTHER_SHMEM, FM_OTHER_LRU, FM_OTHER_KERNEL };

/*
 * A reserved page is handed over only when it is the running kernel's own
 * (kexec-into-auxos-classify.h): its image or the memory behind its struct pages,
 * which full_mem_own_mark() found, and neither tree reserves it.
 */
static bool full_mem_reserved_ours(const struct full_mem_scan *sc, unsigned long pfn)
{
	u64 start = PFN_PHYS(pfn);
	bool named = full_mem_live_full;

	if (!full_mem_avoid_n || !sc->own_bits || pfn >= sc->vm_npfn)
		return false;
	for (unsigned int i = 0; !named && i < full_mem_avoid_n; i++)
		named = overlaps(start, start + PAGE_SIZE, full_mem_avoid[i].start, full_mem_avoid[i].end);
	for (unsigned int i = 0; !named && i < full_mem_live_n; i++)
		named = overlaps(start, start + PAGE_SIZE, full_mem_live[i].start, full_mem_live[i].end);
	return fm_reserved_usable(named, pfn - boot_blocks[0].pfn < boot_blocks[0].nr,
				  test_bit(pfn, sc->own_bits));
}

/* A survey only counts: the runs arrays belong to the jump. */
static bool survey_running;
static void full_mem_print_kinds(const struct full_mem_scan *sc);

/* A folio's state, for the decisions in kexec-into-auxos-classify.h. */
static void full_mem_folio_state(struct folio *folio, struct fm_folio_state *st)
{
	*st = (struct fm_folio_state){
		.lru = folio_test_lru(folio),
		.swapbacked = folio_test_swapbacked(folio),
		.anon = folio_test_anon(folio),
		.swapcache = folio_test_swapcache(folio),
		.unevictable = folio_test_unevictable(folio),
		.mlocked = folio_test_mlocked(folio),
		.has_mapping = folio_mapping(folio) != NULL,
		.has_private = folio_test_private(folio),
		.dirty = folio_test_dirty(folio),
		.writeback = folio_test_writeback(folio),
		.nr_pages = folio_nr_pages(folio),
		.mapcount = folio_mapcount(folio),
		.refcount = folio_ref_count(folio),
	};
}

/* debug counts for survey: what the kernel pages left out look like */
static void full_mem_kern_shape(struct full_mem_scan *sc, struct page *page)
{
	if (PageCompound(page))
		sc->kern[0]++;
	if (page_mapped(page))
		sc->kern[1]++;
	if (page->mapping)
		sc->kern[2]++;
	if (__PageMovable(page))
		sc->kern[3]++;
	if (page_ref_count(page) == 1)
		sc->kern[4]++;
	if (page_ref_count(page) > 1)
		sc->kern[5]++;
}

static enum full_mem_kind full_mem_classify(struct full_mem_scan *sc, unsigned long pfn)
{
	struct fm_folio_state st;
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
		int order = buddy_head_order(page);

		if (order >= 0)
			sc->buddy_left = (1UL << order) - 1;
		return FM_FREE;
	}
	if (PageReserved(page)) {
		if (full_mem_reserved_ours(sc, pfn))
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
	full_mem_folio_state(folio, &st);
	if (fm_file_quiet(&st))
		return FM_FILE;
	if (fm_anon_quiet(&st))
		return FM_ANON;
	if (fm_shmem_quiet(&st))
		return FM_SHMEM;
	if (!folio_test_lru(folio)) {
		sc->other[FM_OTHER_KERNEL]++;
		full_mem_kern_shape(sc, page);
} else if (folio_test_swapbacked(folio) && !folio_test_anon(folio))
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

/* The bitmap's bit for pfn, or -1 past its ranges. */
static s64 bitmap_bit(unsigned long pfn)
{
	for (unsigned int i = bitmap_ranges; i-- > 0;)
		if (pfn >= bitmap_range[i].start_pfn && pfn < bitmap_range[i].end_pfn)
			return bitmap_range[i].first_bit + (pfn - bitmap_range[i].start_pfn);
	return -1;
}

/* A System RAM range the walk enters: the bitmap gives it bits if it has room. */
static void bitmap_add_range(unsigned long start_pfn, unsigned long end_pfn)
{
	u64 room = ((u64)full_mem_bitmap_len - AUXKEXEC_BITMAP_HEADER) * 8;

	if (!full_mem_bitmap || survey_running)
		return;
	if (bitmap_ranges && bitmap_range[bitmap_ranges - 1].end_pfn == start_pfn &&
	    bitmap_bits + (end_pfn - start_pfn) <= room) {
		bitmap_range[bitmap_ranges - 1].end_pfn = end_pfn;
		bitmap_bits += end_pfn - start_pfn;
		return;
	}
	if (bitmap_ranges == AUXKEXEC_BITMAP_RANGES || bitmap_bits + (end_pfn - start_pfn) > room)
		return;
	bitmap_range[bitmap_ranges].start_pfn = start_pfn;
	bitmap_range[bitmap_ranges].end_pfn = end_pfn;
	bitmap_range[bitmap_ranges].first_bit = bitmap_bits;
	bitmap_ranges++;
	bitmap_bits += end_pfn - start_pfn;
}

/* One more usable page for the bitmap. */
static void full_mem_fine_add(struct full_mem_scan *sc, unsigned long pfn)
{
	u8 *bits = full_mem_bitmap + AUXKEXEC_BITMAP_HEADER;
	s64 bit;

	if (!full_mem_bitmap || survey_running)
		return;
	bit = bitmap_bit(pfn);
	if (bit < 0) {
		bitmap_lost += PAGE_SIZE;
		return;
	}
	bits[bit / 8] |= 1U << (bit % 8);
}

static int full_mem_walk(unsigned long start_pfn, unsigned long nr, void *arg)
{
	struct full_mem_scan *sc = arg;
	unsigned long end_pfn = start_pfn + nr;

	sc->ram += (u64)nr << PAGE_SHIFT;
	bitmap_add_range(start_pfn, end_pfn);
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
		if (ok)
			sc->usable += SZ_64K;
	}
	return 0;
}

/* The staged copy of destination page dst: the page the trampoline copies it from. */
static void *staged_page(u64 dst)
{
	struct kexec_into_auxos_entry *slots = page_address(list_head_page);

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

static void bitmap_set_usable(u64 start, u64 end)
{
	u8 *bits = full_mem_bitmap + AUXKEXEC_BITMAP_HEADER;

	for (unsigned long pfn = PHYS_PFN(start); pfn < PHYS_PFN(PAGE_ALIGN(end)); pfn++) {
		s64 bit = bitmap_bit(pfn);

		if (bit >= 0)
			bits[bit / 8] |= 1U << (bit % 8);
	}
}

/*
 * The unusable-memory bitmap: the scan set a bit for every usable page; the
 * destinations are usable too. Invert, pack the header, the ranges and their
 * bits at the front of its room (its rest stays zero) and write it over the
 * staged data. A page outside the ranges is unusable to AuxOS as well. Gives
 * the bytes it marks unusable.
 */
static int full_mem_write_unusable(u64 *unusable)
{
	u8 *bits = full_mem_bitmap + AUXKEXEC_BITMAP_HEADER;
	size_t table = 24 + (size_t)bitmap_ranges * 16, bytes = (bitmap_bits + 7) / 8;
	__be32 *head = (__be32 *)full_mem_bitmap;
	u64 count = 0;

	for (unsigned int i = 0; i < range_count; i++)
		bitmap_set_usable(ranges[i].start, ranges[i].end);
	for (size_t i = 0; i < bytes; i++) {
		bits[i] = ~bits[i];
		/* bits past the last range stay clear */
		if (i == bytes - 1 && bitmap_bits % 8)
			bits[i] &= (1U << (bitmap_bits % 8)) - 1;
		count += hweight8(bits[i]);
	}
	/* the bits move down over the unused range table */
	memmove(full_mem_bitmap + table, bits, bytes);
	memset(full_mem_bitmap + table + bytes, 0, full_mem_bitmap_len - table - bytes);
	head[0] = cpu_to_be32(AUXKEXEC_UNUSABLE_MAGIC);
	head[1] = cpu_to_be32(AUXKEXEC_UNUSABLE_VERSION);
	head[2] = cpu_to_be32(PAGE_SIZE);
	head[3] = cpu_to_be32(bitmap_ranges);
	head[4] = 0;
	head[5] = 0;
	for (unsigned int i = 0; i < bitmap_ranges; i++) {
		__be64 *cell = (__be64 *)(full_mem_bitmap + 24 + i * 16);

		cell[0] = cpu_to_be64(PFN_PHYS(bitmap_range[i].start_pfn));
		cell[1] = cpu_to_be64(bitmap_range[i].end_pfn - bitmap_range[i].start_pfn);
	}
	/* AuxOS refuses a bitmap whose checksum does not match */
	head[4] = cpu_to_be32(crc32_le(~0U, full_mem_bitmap, table + bytes) ^ ~0U);
	*unusable = count << PAGE_SHIFT;
	return staged_write(full_mem_bitmap_reg, full_mem_bitmap, full_mem_bitmap_len) ? 0 : -EFAULT;
}

/*
 * Scan every System RAM page and write the unusable-memory bitmap; /memory
 * goes to AuxOS as it is. AuxOS must find its Image, initramfs and tree inside
 * the bitmap's ranges, or it would take them for the old system's.
 */
static int full_mem_rewrite(void)
{
	struct full_mem_scan sc = {};
	u64 unusable;

	drain_local_pages(NULL);
	bitmap_ranges = 0;
	bitmap_bits = 0;
	bitmap_lost = 0;
	memset(full_mem_bitmap, 0, full_mem_bitmap_len);
	/* only this CPU is left and IRQs are off: the vmap list holds still */
	if (full_mem_vm_bits) {
		full_mem_vm_mark(full_mem_vm_bits, full_mem_vm_npfn);
		sc.vm_bits = full_mem_vm_bits;
		sc.vm_npfn = full_mem_vm_npfn;
	}
	if (full_mem_own_bits) {
		full_mem_own_mark(full_mem_own_bits);
		sc.own_bits = full_mem_own_bits;
	}
	walk_system_ram_range(0, PHYS_PFN(1ULL << 40), &sc, full_mem_walk);
	for (unsigned int i = 0; i < range_count; i++)
		for (unsigned long pfn = PHYS_PFN(ranges[i].start); pfn < PHYS_PFN(PAGE_ALIGN(ranges[i].end)); pfn++)
			if (bitmap_bit(pfn) < 0)
				return -ENOSPC;
	if (full_mem_write_unusable(&unusable))
		return -EFAULT;
	if (unusable < sc.ram)
		return 0;
	/*
	 * Only a failed scan reports: once the bitmap is final nothing may log
	 * (dynamic debug can allocate, a console can start I/O), and a failure
	 * restarts instead of jumping.
	 */
	pr_err("kexec-into-auxos: unusable-memory bitmap: RAM %llu MiB, all %llu MiB unusable in %u ranges\n",
	       sc.ram >> 20, unusable >> 20, bitmap_ranges);
	full_mem_print_kinds(&sc);
	return -ENOSPC;
}

/* What a scan found, by kind, and what the pages it left out are. */
static void full_mem_print_kinds(const struct full_mem_scan *sc)
{
	pr_debug("kexec-into-auxos: full memory by kind (MiB): free %llu file %llu anon %llu slab %llu pgtable %llu kernel-reserved %llu vmalloc %llu; left out: isolated %llu, other %llu\n",
		 (sc->pages[FM_FREE] << PAGE_SHIFT) >> 20, (sc->pages[FM_FILE] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_ANON] << PAGE_SHIFT) >> 20, (sc->pages[FM_SHMEM] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_SLAB] << PAGE_SHIFT) >> 20, (sc->pages[FM_TABLE] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_KERNEL] << PAGE_SHIFT) >> 20, (sc->pages[FM_VMALLOC] << PAGE_SHIFT) >> 20,
		 (sc->pages[FM_FENCED] << PAGE_SHIFT) >> 20, (sc->pages[FM_OTHER] << PAGE_SHIFT) >> 20);
	pr_debug("kexec-into-auxos: other pages (MiB): no struct page %llu, reserved %llu, shmem %llu, held LRU %llu, kernel %llu; page by page %llu qualify, %llu of them in CMA\n",
		 (sc->other[FM_OTHER_INVALID] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_RESERVED] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_SHMEM] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_LRU] << PAGE_SHIFT) >> 20,
		 (sc->other[FM_OTHER_KERNEL] << PAGE_SHIFT) >> 20,
		 (sc->fine_pages << PAGE_SHIFT) >> 20,
		 (sc->cma_pages << PAGE_SHIFT) >> 20);
}

/* the last survey, read back from the parameter: GKI drops pr_debug */
static char survey_result[512] = "not run";

static void survey_record(const struct full_mem_scan *sc)
{
	int r;

	r = scnprintf(survey_result, sizeof(survey_result),
		  "MiB: RAM %llu, 64K %llu, 4K %llu (CMA %llu); free %llu file %llu anon %llu slab %llu pgtable %llu kernel-reserved %llu vmalloc %llu; isolated %llu; other: nopage %llu reserved %llu shmem %llu lru %llu kernel %llu",
		  sc->ram >> 20, sc->usable >> 20,
		  (sc->fine_pages << PAGE_SHIFT) >> 20, (sc->cma_pages << PAGE_SHIFT) >> 20,
		  (sc->pages[FM_FREE] << PAGE_SHIFT) >> 20, (sc->pages[FM_FILE] << PAGE_SHIFT) >> 20,
		  (sc->pages[FM_ANON] << PAGE_SHIFT) >> 20, (sc->pages[FM_SLAB] << PAGE_SHIFT) >> 20,
		  (sc->pages[FM_TABLE] << PAGE_SHIFT) >> 20, (sc->pages[FM_KERNEL] << PAGE_SHIFT) >> 20,
		  (sc->pages[FM_VMALLOC] << PAGE_SHIFT) >> 20, (sc->pages[FM_FENCED] << PAGE_SHIFT) >> 20,
		  (sc->other[FM_OTHER_INVALID] << PAGE_SHIFT) >> 20,
		  (sc->other[FM_OTHER_RESERVED] << PAGE_SHIFT) >> 20,
		  (sc->other[FM_OTHER_SHMEM] << PAGE_SHIFT) >> 20,
		  (sc->other[FM_OTHER_LRU] << PAGE_SHIFT) >> 20,
		  (sc->other[FM_OTHER_KERNEL] << PAGE_SHIFT) >> 20);
	scnprintf(survey_result + r, sizeof(survey_result) - r,
		  "; kernel: compound %llu mapped %llu mapping %llu movable %llu ref1 %llu refN %llu",
		  (sc->kern[0] << PAGE_SHIFT) >> 20, (sc->kern[1] << PAGE_SHIFT) >> 20,
		  (sc->kern[2] << PAGE_SHIFT) >> 20, (sc->kern[3] << PAGE_SHIFT) >> 20,
		  (sc->kern[4] << PAGE_SHIFT) >> 20, (sc->kern[5] << PAGE_SHIFT) >> 20);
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
	mutex_lock(&kexec_into_auxos_lock);
	/* an armed plan's runs are the jump's; the survey only counts */
	survey_running = true;
	walk_system_ram_range(0, PHYS_PFN(1ULL << 40), sc, full_mem_walk);
	survey_running = false;
	mutex_unlock(&kexec_into_auxos_lock);
	kvfree(bits);
	pr_debug("kexec-into-auxos: survey: RAM %llu MiB, %llu MiB in 64 KiB blocks\n",
		 sc->ram >> 20, sc->usable >> 20);
	full_mem_print_kinds(sc);
	survey_record(sc);
	kfree(sc);
	return 0;
}

static int survey_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE, "%s\n", survey_result);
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
	pr_debug("kexec-into-auxos: vm selftest %s\n", vm_selftest_result);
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
	.get = survey_get,
};
module_param_cb(survey, &survey_ops, NULL, 0600);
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
			pr_emerg("kexec-into-auxos: no platform driver %s\n", name);
			continue;
		}
		to_platform_driver(drv)->shutdown = NULL;
		pr_emerg("kexec-into-auxos: %s shutdown hook dropped\n", name);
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
static void kexec_into_auxos_pci_shutdown(struct device *dev)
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
		pci_bus_type.shutdown = kexec_into_auxos_pci_shutdown;
}
#else
static void stop_pci_dma_at_shutdown(void)
{
}
#endif

/*
 * A page the jump may give to AuxOS: free, slab or a page table (memory only
 * this CPU used; the trampoline overwrites it once the MMU is off), or a file
 * or process folio nobody else holds (Android is shut down and only this CPU
 * runs), in a pageblock neither CMA nor isolated. The module's own pages are
 * allocated and fail this. *skip is how many pages the answer covers.
 */
static bool late_page_fit(unsigned long pfn, unsigned long *skip)
{
	struct folio *folio;
	struct page *page;
	int mt;

	*skip = 1;
	if (!pfn_valid(pfn))
		return false;
	page = pfn_to_page(pfn);
	mt = get_pageblock_migratetype(page);
	if (is_migrate_cma(mt) || is_migrate_isolate(mt))
		return false;
	/* a free block's head says its order; its tail pages say nothing */
	for (unsigned int order = 0; order <= MAX_ORDER; order++) {
		unsigned long head = pfn & ~((1UL << order) - 1);
		struct page *hp;

		if (!pfn_valid(head))
			break;
		hp = pfn_to_page(head);
		if (PageBuddy(hp) && buddy_head_order(hp) >= (int)order) {
			*skip = head + (1UL << buddy_head_order(hp)) - pfn;
			return true;
		}
		if (page_ref_count(page))
			break;
	}
	if (PageReserved(page))
		return false;
	folio = page_folio(page);
	if (folio_test_slab(folio))
		return true;
	if (PageTable(page))
		return true;
	return full_mem_file_quiet(folio) || full_mem_anon_quiet(folio);
}

/*
 * The lowest window of len bytes, 2 MB aligned, that late_page_fit() takes
 * page by page, clear of reserved memory, the new tree's reservations and
 * the ranges placed so far (the n runs of busy[]).
 */
static bool late_find(u64 len, const struct kexec_into_auxos_run *busy, unsigned int n, u64 *out)
{
	unsigned long nr = len >> PAGE_SHIFT, step = SZ_2M >> PAGE_SHIFT;
	unsigned long spfn, epfn;
	int i;

	for_each_mem_pfn_range(i, MAX_NUMNODES, &spfn, &epfn, NULL) {
		unsigned long pfn = ALIGN(spfn, step);

		while (pfn + nr <= epfn) {
			u64 start = PFN_PHYS(pfn), end = PFN_PHYS(pfn + nr);
			bool clash = in_reserved_memory(start, end);
			unsigned long p = pfn, skip;

			for (unsigned int j = 0; !clash && j < full_mem_avoid_n; j++)
				clash = overlaps(start, end, full_mem_avoid[j].start, full_mem_avoid[j].end);
			for (unsigned int j = 0; !clash && j < n; j++)
				clash = overlaps(start, end, busy[j].start, busy[j].end);
			if (clash) {
				pfn += step;
				continue;
			}
			while (p < pfn + nr && late_page_fit(p, &skip))
				p += skip;
			if (p >= pfn + nr) {
				*out = start;
				return true;
			}
			pfn = ALIGN(p + 1, step);
		}
	}
	return false;
}

/* A stand-in address moved to where its range was placed; others unchanged. */
static u64 late_move(u64 addr, const u64 *real)
{
	for (unsigned int i = 0; i < range_count; i++)
		if (addr >= late_start[i] && addr - late_start[i] < LATE_STRIDE)
			return real[i] + (addr - late_start[i]);
	return addr;
}

static bool staged_read(u64 dst, void *buf, size_t len)
{
	while (len) {
		size_t off = dst & ~PAGE_MASK, chunk = min_t(size_t, len, PAGE_SIZE - off);
		void *page = staged_page(dst - off);

		if (!page)
			return false;
		memcpy(buf, page + off, chunk);
		dst += chunk;
		buf += chunk;
		len -= chunk;
	}
	return true;
}

/* Move a staged initramfs property from its stand-in to the placed address. */
static int late_move_prop(u64 at, const u64 *real)
{
	__be64 cell;
	u64 v;

	if (!staged_read(at, &cell, sizeof(cell)))
		return -EFAULT;
	v = be64_to_cpu(cell);
	if (late_move(v, real) == v)
		return -EINVAL;
	cell = cpu_to_be64(late_move(v, real));
	return staged_write(at, &cell, sizeof(cell)) ? 0 : -EFAULT;
}

/*
 * KEXEC_INTO_AUXOS_PLAN_LATE, at the jump: place every range, largest
 * first, where nothing of Android's still lives; then rewrite the tree's
 * initramfs properties, every copy's destination, the full map's reg and
 * the entry and tree addresses from the stand-ins to those places.
 */
static char late_why[96];

static int late_place(void)
{
	u64 real[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	unsigned int order[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	struct kexec_into_auxos_run busy[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	struct kexec_into_auxos_entry *slots = page_address(list_head_page);
	int r;

	/* per-CPU free lists hold free pages that are not PageBuddy */
	drain_local_pages(NULL);
	for (unsigned int i = 0; i < range_count; i++)
		order[i] = i;
	for (unsigned int i = 1; i < range_count; i++)
		for (unsigned int j = i; j && ranges[order[j]].end - ranges[order[j]].start >
		     ranges[order[j - 1]].end - ranges[order[j - 1]].start; j--)
			swap(order[j], order[j - 1]);
	for (unsigned int k = 0; k < range_count; k++) {
		unsigned int i = order[k];
		u64 len = ranges[i].end - ranges[i].start;

		if (!late_find(len, busy, k, &real[i])) {
			scnprintf(late_why, sizeof(late_why), "no window of %#llx bytes for range %u at the jump",
				  len, i);
			return -ENOSPC;
		}
		busy[k] = (struct kexec_into_auxos_run){ real[i], real[i] + len };
	}
	if (late_initrd_start) {
		r = late_move_prop(late_initrd_start, real);
		if (!r)
			r = late_move_prop(late_initrd_end, real);
		if (r) {
			scnprintf(late_why, sizeof(late_why), "initramfs properties not moved (%d)", r);
			return r;
		}
	}
	for (unsigned int i = 0;; i++) {
		if (slots[i].dst == ENTRY_END)
			break;
		if (slots[i].dst == ENTRY_NEXT) {
			slots = phys_to_virt(slots[i].src);
			i = -1U;
			continue;
		}
		slots[i].dst = late_move(slots[i].dst, real);
	}
	full_mem_bitmap_reg = late_move(full_mem_bitmap_reg, real);
	entry_addr = late_move(entry_addr, real);
	dtb_addr = late_move(dtb_addr, real);
	for (unsigned int i = 0; i < range_count; i++) {
		u64 len = ranges[i].end - ranges[i].start;

		ranges[i] = (struct kexec_into_auxos_range){
			.start = real[i], .end = real[i] + len, .filled = true,
		};
		pr_debug("kexec-into-auxos: placed [%#llx, %#llx)\n", ranges[i].start, ranges[i].end);
	}
	return 0;
}

/*
 * debug: writing lengths, comma separated and largest first, runs
 * late_place()'s search for them on the live system; reading gives where the
 * last one fits, or which does not, and the longest run of pages the jump
 * could take. Pages change state meanwhile, so this is an estimate.
 */
static char late_survey_result[400] = "not run";

enum late_block {
	LB_INVALID, LB_CMA, LB_RESERVED, LB_LRU, LB_MOVABLE, LB_VMALLOC, LB_KERNEL, LB_UNREF,
	LB_COMPOUND, LB_KINDS
};

/* Why late_page_fit() refused a page, for the survey. */
static enum late_block late_block_kind(unsigned long pfn, const unsigned long *vm_bits,
				       unsigned long vm_npfn)
{
	struct page *page;
	int mt;

	if (!pfn_valid(pfn))
		return LB_INVALID;
	page = pfn_to_page(pfn);
	mt = get_pageblock_migratetype(page);
	if (is_migrate_cma(mt) || is_migrate_isolate(mt))
		return LB_CMA;
	if (PageReserved(page))
		return LB_RESERVED;
	if (PageCompound(page) && !folio_test_lru(page_folio(page)))
		return LB_COMPOUND;
	if (PageLRU(page))
		return LB_LRU;
	if (__PageMovable(page))
		return LB_MOVABLE;
	if (vm_bits && pfn < vm_npfn && test_bit(pfn, vm_bits))
		return LB_VMALLOC;
	if (!page_ref_count(page))
		return LB_UNREF;
	return LB_KERNEL;
}

static int late_survey_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE, "%s\n", late_survey_result);
}

static int late_survey_set(const char *val, const struct kernel_param *kp)
{
	struct kexec_into_auxos_run busy[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
	unsigned long spfn, epfn, best = 0, best_pfn = 0;
	unsigned long kinds[LB_KINDS] = { 0 }, blocks = 0, clean = 0;
	unsigned long *vm_bits, vm_npfn = 0;
	char *list, *cur, *tok;
	unsigned int n = 0;
	u64 len = 0, at = 0;
	bool found = true;
	int r = 0, i;

	list = kstrdup(val, GFP_KERNEL);
	if (!list)
		return -ENOMEM;
	cur = strim(list);
	vm_bits = full_mem_vm_alloc(&vm_npfn);
	if (vm_bits) {
		spin_lock(&vmap_area_lock);
		full_mem_vm_mark(vm_bits, vm_npfn);
		spin_unlock(&vmap_area_lock);
	}
	mutex_lock(&kexec_into_auxos_lock);
	while (found && (tok = strsep(&cur, ","))) {
		r = kstrtou64(tok, 0, &len);
		if (!r && (!len || PAGE_ALIGN(len) < len || n == ARRAY_SIZE(busy)))
			r = -EINVAL;
		if (r)
			break;
		len = PAGE_ALIGN(len);
		found = late_find(len, busy, n, &at);
		if (found)
			busy[n++] = (struct kexec_into_auxos_run){ at, at + len };
	}
	kfree(list);
	if (r) {
		mutex_unlock(&kexec_into_auxos_lock);
		kvfree(vm_bits);
		return r;
	}
	for_each_mem_pfn_range(i, MAX_NUMNODES, &spfn, &epfn, NULL) {
		unsigned long run = 0, pfn = spfn, skip, blk = -1UL;
		bool blk_clean = false;

		while (pfn < epfn) {
			if ((pfn >> (21 - PAGE_SHIFT)) != blk) {
				if (blk != -1UL && blk_clean)
					clean++;
				blk = pfn >> (21 - PAGE_SHIFT);
				blk_clean = true;
				blocks++;
			}
			if (late_page_fit(pfn, &skip)) {
				/* stop at the 2 MB block's end so each block is counted */
				skip = min3(skip, epfn - pfn, ((blk + 1) << (21 - PAGE_SHIFT)) - pfn);
				run += skip;
				if (run > best) {
					best = run;
					best_pfn = pfn + skip - run;
				}
			} else {
				kinds[late_block_kind(pfn, vm_bits, vm_npfn)]++;
				blk_clean = false;
				run = 0;
			}
			pfn += skip;
		}
		if (blk != -1UL && blk_clean)
			clean++;
		cond_resched();
	}
	mutex_unlock(&kexec_into_auxos_lock);
	kvfree(vm_bits);
	if (found)
		r = scnprintf(late_survey_result, sizeof(late_survey_result),
			      "fits: %u, last %#llx bytes at %#llx", n, len, at);
	else
		r = scnprintf(late_survey_result, sizeof(late_survey_result),
			      "no window of %#llx bytes after %u", len, n);
	scnprintf(late_survey_result + r, sizeof(late_survey_result) - r,
		  "; longest run %lu MiB at %#llx; 2 MB blocks %lu, clean %lu; refused pages:"
		  " invalid %lu cma %lu reserved %lu lru %lu movable %lu vmalloc %lu kernel %lu unref %lu"
		  " compound %lu",
		  best >> (20 - PAGE_SHIFT), (u64)PFN_PHYS(best_pfn), blocks, clean,
		  kinds[LB_INVALID], kinds[LB_CMA], kinds[LB_RESERVED], kinds[LB_LRU],
		  kinds[LB_MOVABLE], kinds[LB_VMALLOC], kinds[LB_KERNEL], kinds[LB_UNREF],
		  kinds[LB_COMPOUND]);
	return 0;
}

static const struct kernel_param_ops late_survey_ops = {
	.set = late_survey_set,
	.get = late_survey_get,
};
module_param_cb(late_survey, &late_survey_ops, NULL, 0600);
MODULE_PARM_DESC(late_survey, "debug: write a length to look for a window the jump could place it in, read the result");

/*
 * AuxOS starts on CPU 0 and runs at the level Android left there until its
 * own cpufreq driver comes up: hold CPU 0's policy at its top level from
 * here on. Every other policy keeps what Android chose.
 */
static void raise_boot_cpu(void)
{
	static struct freq_qos_request req;
	struct cpufreq_policy *policy;

	policy = cpufreq_cpu_get(0);
	if (!policy)
		return;
	if (freq_qos_add_request(&policy->constraints, &req, FREQ_QOS_MIN,
				 policy->cpuinfo.max_freq) >= 0)
		flush_work(&policy->update);
	cpufreq_driver_target(policy, policy->cpuinfo.max_freq, CPUFREQ_RELATION_H);
	cpufreq_cpu_put(policy);
}

/*
 * Every process is gone by now, and what they held went back to the clean
 * page cache and to the shrinkable pools (dma-buf heaps, the GPU's): pages
 * there are allocated, so the scan could not hand them over. Drop them while
 * the filesystems are still up, as writing 3 to drop_caches does; the
 * kernel exports no call for it.
 */
static void drop_caches(void)
{
	struct file *knob;
	loff_t pos = 0;

	knob = filp_open("/proc/sys/vm/drop_caches", O_WRONLY, 0);
	if (IS_ERR(knob))
		return;
	kernel_write(knob, "3", 1, &pos);
	filp_close(knob, NULL);
}

static int kexec_into_auxos_reboot(struct notifier_block *nb, unsigned long action, void *data)
{
	unsigned int self;

	if (action != SYS_RESTART || !data || !trigger || strcmp(data, trigger))
		return NOTIFY_DONE;
	mutex_lock(&kexec_into_auxos_lock);
	if (!armed) {
		mutex_unlock(&kexec_into_auxos_lock);
		pr_emerg("kexec-into-auxos: reboot,kexec-into-auxos without a loaded image; restarting\n");
		return NOTIFY_DONE;
	}
	pr_emerg("kexec-into-auxos: shutting Android down\n");
	raise_boot_cpu();
	drop_shutdown_hooks();
	stop_pci_dma_at_shutdown();
	/*
	 * kernel_kexec()'s order. Reboot notifiers run first thing in
	 * kernel_restart_prepare(), the last of them being this one: do the
	 * rest of it here, then what kernel_kexec() does after it.
	 */
	system_state = SYSTEM_RESTART;
	usermodehelper_disable();
	if (full_mem)
		drop_caches();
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
	/* the last message: from the scan on nothing may log or allocate */
	pr_emerg("kexec-into-auxos: entering AuxOS at %#llx, tree %#llx\n", entry_addr, dtb_addr);
	local_irq_disable();
	local_daif_mask();
	/* nothing on this CPU can change a page's state while it is classified */
	if (late && late_place())
		restart_now(late_why);
	if (full_mem && full_mem_rewrite())
		restart_now("the full memory map could not be written");
	jump();
}

static struct notifier_block kexec_into_auxos_nb = {
	.notifier_call = kexec_into_auxos_reboot,
	.priority = INT_MIN,	/* after every other reboot notifier */
};

/*
 * Closing the socket a plan came through before arming drops that plan.
 * netlink_release() frees the port before it notifies, so a new socket may
 * hold the same port by now: only the owner, orphaned (SOCK_DEAD) before
 * the notifier runs, is the one being released.
 */
static int kexec_into_auxos_netlink_event(struct notifier_block *nb, unsigned long event, void *ptr)
{
	struct netlink_notify *n = ptr;

	if (event != NETLINK_URELEASE || n->protocol != NETLINK_GENERIC ||
	    !net_eq(n->net, &init_net) || !n->portid ||
	    READ_ONCE(plan_owner_portid) != n->portid)
		return NOTIFY_DONE;
	mutex_lock(&kexec_into_auxos_lock);
	if (!armed && plan_owner && plan_owner_portid == n->portid &&
	    sock_flag(plan_owner, SOCK_DEAD))
		free_all();
	mutex_unlock(&kexec_into_auxos_lock);
	return NOTIFY_DONE;
}

static struct notifier_block kexec_into_auxos_netlink_nb = {
	.notifier_call = kexec_into_auxos_netlink_event,
};

static int __init kexec_into_auxos_init(void)
{
	int r = netlink_register_notifier(&kexec_into_auxos_netlink_nb);

	if (r)
		return r;
	r = genl_register_family(&kexec_into_auxos_genl);
	if (r) {
		netlink_unregister_notifier(&kexec_into_auxos_netlink_nb);
		return r;
	}
	r = register_reboot_notifier(&kexec_into_auxos_nb);
	if (r) {
		genl_unregister_family(&kexec_into_auxos_genl);
		netlink_unregister_notifier(&kexec_into_auxos_netlink_nb);
		return r;
	}
	pr_info("kexec-into-auxos: ready, trampoline %zu bytes\n",
		(size_t)(kexec_into_auxos_tramp_end - kexec_into_auxos_tramp));
	if (skip_shutdown && *skip_shutdown)
		pr_warn("kexec-into-auxos: debug: the jump skips the shutdown hooks of %s\n",
			skip_shutdown);
	return 0;
}

static void __exit kexec_into_auxos_exit(void)
{
	unregister_reboot_notifier(&kexec_into_auxos_nb);
	genl_unregister_family(&kexec_into_auxos_genl);
	netlink_unregister_notifier(&kexec_into_auxos_netlink_nb);
	mutex_lock(&kexec_into_auxos_lock);
	free_all();
	mutex_unlock(&kexec_into_auxos_lock);
}

module_init(kexec_into_auxos_init);
module_exit(kexec_into_auxos_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Boot AuxOS from a running Android");
/* kernel_read(), for the segment files */
MODULE_IMPORT_NS(ANDROID_GKI_VFS_EXPORT_ONLY);
