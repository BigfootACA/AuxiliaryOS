// SPDX-License-Identifier: GPL-2.0
/*
 * kexec-into-auxos: placing the ranges at the jump
 * (KEXEC_INTO_AUXOS_PLAN_LATE). Until then every range sits at a stand-in
 * address above all RAM; once Android is shut down and only this CPU runs,
 * each range goes where nothing of Android's still lives, and every staged
 * address that names a stand-in is moved there.
 */
#include <linux/memblock.h>
#include <linux/page-isolation.h>
#include <linux/pagemap.h>
#include "kexec-into-auxos-internal.h"

/*
 * A page the jump may give to AuxOS: free, slab or a page table (memory only
 * this CPU used; the trampoline overwrites it once the MMU is off), or a file
 * or process folio nobody else holds (Android is shut down and only this CPU
 * runs), in a pageblock neither CMA nor isolated. The module's own pages are
 * allocated and fail this. *skip is how many pages the answer covers.
 */
bool late_page_fit(unsigned long pfn, unsigned long *skip)
{
	struct fm_folio_state st;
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
	full_mem_folio_state(folio, &st);
	return fm_file_quiet(&st) || fm_anon_quiet(&st);
}

/*
 * The lowest window of len bytes, 2 MB aligned, that late_page_fit() takes
 * page by page, clear of reserved memory, the new tree's reservations and
 * the ranges placed so far (the n runs of busy[]).
 */
bool late_find(u64 len, const struct kexec_into_auxos_run *busy, unsigned int n, u64 *out)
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
char late_why[96];

int late_place(void)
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
	}
	return 0;
}
