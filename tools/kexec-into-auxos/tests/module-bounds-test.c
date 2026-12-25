// SPDX-License-Identifier: GPL-2.0
/*
 * Host checks for the module's reserved-memory arithmetic and unusable-memory
 * bitmap bounds, built against a small kernel shim.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kexec-into-auxos-internal.h"

struct kexec_into_auxos_run full_mem_live[FULL_MEM_MAX_LIVE];
unsigned int full_mem_live_n;
bool full_mem_live_full;
struct kexec_into_auxos_range ranges[KEXEC_INTO_AUXOS_MAX_SEGMENTS];
unsigned int range_count;
struct list_head owned_pages;
struct kexec_into_auxos_run lpi_tables[LPI_TABLES_MAX];
unsigned int lpi_table_count;
bool survey_running;
struct hlist_bl_head *dentry_hashtable;
unsigned int d_hash_shift;
struct hlist_head *inode_hashtable;
unsigned int i_hash_shift;
char *log_buf;
u32 log_buf_len;
void *prb;
struct kia_prb_desc_ring printk_rb_dynamic;
struct device_node *of_root;
const void *initial_boot_params;
unsigned long *full_mem_vm_bits;
unsigned long full_mem_vm_npfn;
unsigned long *full_mem_own_bits;
u8 *full_mem_bitmap;
u64 full_mem_bitmap_reg;
u32 full_mem_bitmap_len;

/* the list of shared memory has a test of its own */
bool shared_write(void)
{
	return true;
}

struct test_range {
	unsigned long start_pfn, nr_pages;
	bool usable;
};

static struct test_range test_ranges[128];
static int test_range_count;
static struct device_node *fake_reserved_root;

struct device_node *of_find_node_by_path(const char *path)
{
	return fake_reserved_root && !strcmp(path, "/reserved-memory") ? fake_reserved_root : NULL;
}

struct reserved_mem *of_reserved_mem_lookup(struct device_node *np)
{
	return np ? np->rmem : NULL;
}

int of_address_to_resource(struct device_node *np, int index, struct resource *res)
{
	if (!np || !np->has_res || index)
		return -EINVAL;
	*res = np->res;
	return 0;
}

struct device_node *of_find_all_nodes(struct device_node *prev)
{
	(void)prev;
	return NULL;
}

const __be32 *of_get_property(struct device_node *np, const char *name, int *lenp)
{
	(void)np;
	(void)name;
	(void)lenp;
	return NULL;
}

char _text[1], _end[1];

int walk_system_ram_range(unsigned long start_pfn, unsigned long nr_pages, void *arg,
			  int (*func)(unsigned long, unsigned long, void *))
{
	int i;

	(void)start_pfn;
	(void)nr_pages;
	for (i = 0; i < test_range_count; i++)
		if (func(test_ranges[i].start_pfn, test_ranges[i].nr_pages, arg))
			return -1;
	return 0;
}

int full_mem_walk(unsigned long start_pfn, unsigned long nr, void *arg)
{
	struct full_mem_scan *sc = arg;
	unsigned long pfn;

	sc->ram += (u64)nr << PAGE_SHIFT;
	bitmap_add_range(start_pfn, start_pfn + nr);
	for (int i = 0; i < test_range_count; i++)
		if (test_ranges[i].start_pfn == start_pfn && test_ranges[i].usable)
			for (pfn = start_pfn; pfn < start_pfn + nr; pfn++)
				full_mem_fine_add(sc, pfn);
	return 0;
}

void drain_local_pages(struct zone *zone)
{
	(void)zone;
}

void full_mem_vm_mark(unsigned long *bits, unsigned long npfn)
{
	(void)bits;
	(void)npfn;
}

void full_mem_own_mark(unsigned long *bits)
{
	(void)bits;
}

bool full_mem_kva_phys(unsigned long va, phys_addr_t *pa, unsigned long *len)
{
	(void)va;
	(void)pa;
	(void)len;
	return false;
}

void full_mem_print_kinds(const struct full_mem_scan *sc)
{
	(void)sc;
}

bool staged_write(u64 dst, const void *buf, size_t len)
{
	(void)dst;
	(void)buf;
	(void)len;
	return true;
}

static int pass, fail;

static void check(bool ok, const char *name)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (ok)
		pass++;
	else
		fail++;
}

static void reset_ranges(void)
{
	test_range_count = 0;
}

static void add_range(unsigned long start_pfn, unsigned long nr, bool usable)
{
	test_ranges[test_range_count++] = (struct test_range){ start_pfn, nr, usable };
}

static int run_bitmap(int room_bits)
{
	static u8 bitmap[KEXEC_INTO_AUXOS_BITMAP_HEADER + 4096];

	full_mem_bitmap = bitmap;
	full_mem_bitmap_reg = 0x10000;
	full_mem_bitmap_len = KEXEC_INTO_AUXOS_BITMAP_HEADER + (u32)((room_bits + 7) / 8);
	return full_mem_rewrite();
}

static struct device_node rmem_node;
static struct device_node res_node;
static struct device_node fake_root;
static struct reserved_mem overflow_rmem;

int main(void)
{
	INIT_LIST_HEAD(&owned_pages);
	res_node.has_res = true;
	res_node.res.start = UINT64_MAX - 0xfffULL;
	res_node.res.end = UINT64_MAX;

	overflow_rmem.base = UINT64_MAX - 0xfffULL;
	overflow_rmem.size = 0x1000;
	rmem_node.children = NULL;
	rmem_node.sibling = NULL;
	rmem_node.rmem = &overflow_rmem;
	fake_root.children = &rmem_node;
	fake_reserved_root = &fake_root;
	check(in_reserved_memory(0, PAGE_SIZE),
	      "a wrapping reserved_mem base+size is treated as reserved");

	res_node.children = NULL;
	res_node.sibling = NULL;
	res_node.rmem = NULL;
	fake_root.children = &res_node;
	fake_reserved_root = &fake_root;
	check(in_reserved_memory(0, PAGE_SIZE),
	      "a reserved resource ending at UINT64_MAX is treated as reserved");

	fake_root.children = &rmem_node;
	fake_reserved_root = &fake_root;
	rmem_node.rmem = &overflow_rmem;
	full_mem_live_n = 0;
	full_mem_live_full = false;
	full_mem_collect_live();
	check(full_mem_live_full,
	      "a wrapping reserved_mem makes the live reservation table full");

	fake_root.children = &res_node;
	fake_reserved_root = &fake_root;
	res_node.rmem = NULL;
	full_mem_live_n = 0;
	full_mem_live_full = false;
	full_mem_collect_live();
	check(full_mem_live_full,
	      "a wrapping reserved resource makes the live reservation table full");

	/* what Linux returns for a reg of zero size: the end is one below the start */
	res_node.res.start = 0;
	res_node.res.end = UINT64_MAX;
	check(!in_reserved_memory(0, PAGE_SIZE),
	      "an empty reg at address 0 reserves nothing");
	full_mem_collect_live();
	check(!full_mem_live_full && !full_mem_live_n,
	      "an empty reg at address 0 leaves the live reservation table alone");

	res_node.res.start = 0x80001000;
	res_node.res.end = 0x80000fff;
	check(!in_reserved_memory(0x80000000, 0x80400000),
	      "an empty reg inside a window reserves nothing");
	full_mem_collect_live();
	check(!full_mem_live_full && !full_mem_live_n,
	      "an empty reg inside RAM leaves the live reservation table alone");

	res_node.res.end = 0x80001fff;
	check(in_reserved_memory(0x80000000, 0x80400000) &&
	      !in_reserved_memory(0x80002000, 0x80400000),
	      "a one-page reg still reserves its page and no more");
	full_mem_collect_live();
	check(!full_mem_live_full && full_mem_live_n == 1 &&
	      full_mem_live[0].start == 0x80001000 && full_mem_live[0].end == 0x80002000,
	      "a one-page reg is still listed in the live reservation table");

	reset_ranges();
	for (int i = 0; i < KEXEC_INTO_AUXOS_BITMAP_RANGES + 1; i++)
		add_range(0x1000 + (unsigned long)i * 0x100, 1, false);
	check(run_bitmap(4096) == -ENOSPC,
	      "more than 64 System RAM ranges fail finalization");

	reset_ranges();
	add_range(0x1000, 64, false);
	add_range(0x2000, 64, false);
	check(run_bitmap(64) == -ENOSPC,
	      "a bitmap room overflow fails finalization");

	reset_ranges();
	add_range(0x1000, 64, true);
	add_range(0x2000, 1, true);
	check(run_bitmap(64) == -ENOSPC,
	      "usable pages outside the bitmap ranges fail finalization");

	fake_reserved_root = NULL;
	return fail != 0;
}
