/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel memory tester
 *
 * The self tests check that the allocators hand out the right addresses. This
 * checks that the memory behind those addresses actually stores what is
 * written to it: the classic memtester pattern set, run in kernel space over
 * buddy pages and over a vmalloc region.
 *
 * Enable with memtest=<size> on the kernel command line, for example
 * memtest=4M. A bare memtest= uses a small default so a boot stays quick.
 *
 */

#ifndef _KERNEL_MEMTEST_H
#define _KERNEL_MEMTEST_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct memtest_report memtest_report;

#if defined(HAVE_size_t)&&defined(HAVE_uintn_t)&&defined(HAVE_bool)
struct memtest_report{
	// how many of the individual pattern tests ran and how many found a fault
	size_t tests_run;
	size_t tests_failed;
	// total mismatching words across every test
	size_t errors;
	// the first mismatch seen, only valid when have_bad is true
	uintn_t bad_addr;
	uintn_t bad_expect;
	uintn_t bad_actual;
	bool have_bad;
};
#define HAVE_memtest_report

/*
 * kernel/mm/memtest.c: run every pattern over one already mapped region.
 *
 * The region is split in half internally, so it must be at least two words
 * long and is rounded down to a multiple of the word size. Returns true when
 * every pattern passed. The report may be NULL.
 */
extern bool memtest_region(void*base,size_t len,memtest_report*report);

// kernel/mm/memtest.c: test len bytes taken from the page allocator
extern bool memtest_pages(size_t len,memtest_report*report);

// kernel/mm/memtest.c: test len bytes of demand paged vmalloc memory
extern bool memtest_vmalloc(size_t len,memtest_report*report);

// kernel/mm/memtest.c: test the slab allocator by walking every size class
extern bool memtest_slab(memtest_report*report);

/*
 * kernel/mm/memtest.c: prove the checker notices a corrupted word. A tester
 * that cannot see a fault would report a pass on broken memory, so the mm
 * self test drives this on every run.
 */
extern bool memtest_verify_detection(void);
#endif

// kernel/mm/memtest.c: the memtest= command line entry point
extern void memtest_main(void);

#ifdef __cplusplus
}
#endif
#endif
