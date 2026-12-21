/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* fmreclaim's probe of one list entry, with its hardware steps replaceable for tests. */
#ifndef ARM64_FMRECLAIM_INTERNAL_H
#define ARM64_FMRECLAIM_INTERNAL_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page-range.h>

#define FMP_KINDS 10
#define FMP_PROBE_VERSION 1U
#define FMP_PROBE_LIST_PROP "kexec-lkm,probe-list"
#define FMP_PROBE_COUNT_PROP "kexec-lkm,probe-count"
#define FMP_PROBE_ENTRY_SIZE_PROP "kexec-lkm,probe-entry-size"
#define FMP_PROBE_VERSION_PROP "kexec-lkm,probe-version"

/* Version 1 stores each source class in the upper byte of its kind field. */
/* The low byte keeps the page-state kind; the upper byte is the hand-over
 * producer's ownership proof.  An absent or unknown proof is rejected. */
enum fmp_source{
	FMP_SOURCE_UNKNOWN=0, /* no ownership proof; reject */
	FMP_SOURCE_CPU_EXCLUSIVE=1, /* the producer proved no device/firmware mapping */
	FMP_SOURCE_DMA_BUF=2, /* buffer may be used by a DMA reader or writer */
	FMP_SOURCE_DMA_PINNED=3, /* page is pinned for a device */
	FMP_SOURCE_IOMMU=4, /* a device translation may reach the page */
	FMP_SOURCE_FIRMWARE=5, /* firmware may retain a reference */
};
#define FMP_KIND_MASK 0xffU
#define FMP_SOURCE_SHIFT 8U
#define FMP_ENT_KIND(_kind,_source) \
	((uint32_t)(_kind)|((uint32_t)(_source)<<FMP_SOURCE_SHIFT))
#define FMP_ENTRY_KIND(_kind) ((uint32_t)(_kind)&FMP_KIND_MASK)
#define FMP_ENTRY_SOURCE(_kind) ((uint32_t)(_kind)>>FMP_SOURCE_SHIFT)

struct fmp_ent{
	uint64_t addr;
	uint32_t pages;
	uint32_t kind;
};

struct mm_page_range;
struct fmp_run{
	uint64_t addr;
	uint32_t pages;
	uint32_t kind;
	struct mm_page_range*held;	/* claimed until checked */
	bool unverified;	/* a failed claim quarantined free pages for a later check */
	bool reserved;	/* registered as MEM_RESERVED until PROBE_INIT */
	bool metadata;	/* page metadata covers the reservation */
};

enum{FMP_TOTAL,FMP_SKIP,FMP_LENT,FMP_RO,FMP_DIRTY,FMP_CLEAN,FMP_STATS};

typedef struct fmp_ops{
	void*(*map)(uint64_t addr,uint64_t len,mem_type type);
	void(*unmap)(void*va,uint64_t len);
	void(*clean_invalidate)(void*alias,uint64_t len);
	/* 0 when the access completed, nonzero when it aborted */
	int(*read)(const volatile uint64_t*addr,uint64_t*out);
	int(*write)(volatile uint64_t*addr,uint64_t value);
	bool(*conflicts)(uint64_t addr,uint64_t len);
	uint64_t chunk;		/* bytes mapped at a time, whole pages */
	int(*add)(uint64_t addr,uint64_t len,mem_type type);
	mm_page_range*(*claim)(const mm_page_range_request*request);
	size_t(*quarantine)(uintn_t start,size_t pages);
	/* 0: no retained translation, nonzero: mapped or cannot be confirmed */
	int(*smmu_check)(uint64_t addr,uint64_t len);
}fmp_ops;

/* The word every accessible page gets at phys (and is checked for at PROBE_INIT). */
extern uint64_t fmreclaim_pattern(uint64_t phys);
extern unsigned fmreclaim_pattern_mair_for_test(uint64_t phys);
extern bool fmreclaim_pattern_fill_for_test(uint64_t phys);
extern bool fmreclaim_pattern_check_for_test(uint64_t phys);
extern int fmreclaim_add_reserved_for_test(uint64_t addr,uint64_t len);
extern size_t fmreclaim_metadata_for_test(struct fmp_run*run,
	mm_fmreclaim_range*ranges,size_t cap);
extern size_t fmreclaim_capacity_for_test(struct fmp_run*runs,size_t count);
/*
 * Probe one entry through ops into runs (cap of them), adding to stat. For
 * tests only: it swaps the boot state, so it must not run during a reclaim.
 */
extern size_t fmreclaim_probe_for_test(const fmp_ops*ops,const struct fmp_ent*entry,
	struct fmp_run*runs,size_t cap,uint64_t stat[FMP_STATS][FMP_KINDS]);
extern int fmreclaim_hold_for_test(const fmp_ops*ops,struct fmp_run*runs,size_t count);
extern size_t fmreclaim_early_for_test(const fmp_ops*ops,
	const struct fmp_ent*entries,size_t count,struct fmp_run*runs,size_t cap,
	uint64_t stat[FMP_STATS][FMP_KINDS]);
extern size_t fmreclaim_fdt_for_test(const fmp_ops*ops,const void*tree,
	struct fmp_run*runs,size_t cap,uint64_t stat[FMP_STATS][FMP_KINDS]);
extern int fmreclaim_probe_repeat_for_test(const fmp_ops*ops,
	const struct fmp_ent*entries,size_t count,struct fmp_run*runs,size_t cap,
	size_t counts[4]);
#endif
