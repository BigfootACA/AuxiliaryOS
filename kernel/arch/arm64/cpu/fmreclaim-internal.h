/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* fmreclaim's steps, with the hardware behind them replaceable for tests. */
#ifndef ARM64_FMRECLAIM_INTERNAL_H
#define ARM64_FMRECLAIM_INTERNAL_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>

/*
 * /chosen auxiliaryos,shared-memory, from whoever handed the machine over:
 * the memory another owner (the secure world, another VM) may write while
 * AuxOS can access it too, which no access can tell. Big-endian: u32
 * version, u32 count, then per entry u64 base and u64 length in bytes, 0
 * where only the address is known. An empty list says there is none; no
 * property, or a version this kernel does not know, says nothing.
 */
#define FMR_SHARED_PROP "auxiliaryos,shared-memory"
#define FMR_SHARED_VERSION 1U
#define FMR_SHARED_MAX 1024U

/* A hole of this many pages or more stays: it takes one entry of the next OS's map. */
#define FMR_HOLE_PAGES 64U

typedef enum fmr_state{
	FMR_HELD,	/* accessible, holds the pattern */
	FMR_SHARED,	/* on the old system's list */
	FMR_LENT,	/* a page of it aborted on a read: not in our stage 2 */
	FMR_READ_ONLY,	/* a page of it aborted on a write only */
	FMR_WRITTEN,	/* held, and then changed by someone else */
	FMR_UNTRIED,	/* the run stopped before it */
	FMR_STATES
}fmr_state;

typedef struct fmr_hole{
	uint64_t base;
	uint16_t pages;
	uint8_t state;
}fmr_hole;

typedef struct fmr_ops{
	/* Maps the hole at window: as device memory to try it, else as normal non-cacheable memory. */
	int(*map)(void*window,uint64_t phys,size_t len,bool device);
	void(*unmap)(void*window,size_t len);
	/* 0 when the access completed, nonzero when it aborted */
	int(*read)(const volatile uint64_t*addr,uint64_t*out);
	int(*write)(volatile uint64_t*addr,uint64_t value);
	/* whether the last abort is what a page outside our stage 2 gives */
	bool(*expected_abort)(const volatile uint64_t*addr);
	void(*clean_invalidate)(void*window,size_t len);
}fmr_ops;

typedef struct fmr_change{
	uint64_t phys;
	uint64_t value;
	uint64_t seconds;
}fmr_change;
#define FMR_CHANGES 32U

typedef struct fmr_run{
	const fmr_ops*ops;
	void*window;	/* FMR_HOLE_PAGES of address space */
	fmr_hole*holes;
	size_t count;
	const char*stopped;	/* why nothing, or nothing more, was tried */
	uint64_t abort_esr;
	fmr_change changes[FMR_CHANGES];
	size_t changed;		/* pages, also those past the array */
	bool tried;		/* else stopped says what to wait for */
}fmr_run;

/* 0 with a list (also an empty one), ENOENT without, EBADMSG when it does not hold together. */
extern int fmr_shared_check(const void*prop,int len,uint32_t*count);
extern bool fmr_shared_hit(const void*prop,uint32_t count,uint64_t base,uint64_t len);
extern uint64_t fmr_pattern(uint64_t phys);
/* Tries every hole and gives the accessible ones the pattern. */
extern void fmr_try(fmr_run*run,const void*shared,uint32_t shared_count);
/* Checks the pattern of the held holes; gives the pages found changed this time. */
extern size_t fmr_verify(fmr_run*run);
/* The holes under FMR_HOLE_PAGES in the tree's banks; NULL holes only counts them. */
extern size_t fmr_find(fdt tree,fmr_hole*holes,size_t cap);
/* This boot's run, tried now if it was not yet; NULL without fmreclaim= or a handover. */
extern fmr_run*fmr_measure_now(void);
#endif
