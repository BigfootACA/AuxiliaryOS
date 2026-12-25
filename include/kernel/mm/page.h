/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Physical page frames and the page allocator
 *
 * Boot and hotplug memory both use descriptors in separately allocated,
 * permanently published extents. mem_map points at the first boot extent for
 * compatibility with early callers; lookups walk the extents. Stable PFNs and
 * extent IDs keep conversion and buddy operations valid without invalidating
 * existing page pointers.
 *
 * Pages handed out by this allocator always live in the linear map window at
 * VIRT_MEMORY_START, so the virt/phys/page conversions below are arithmetic
 * rather than a page table walk.
 *
 */

#ifndef _KERNEL_PAGE_H
#define _KERNEL_PAGE_H
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/nodemask.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct page page;
struct address_space;
typedef struct kmem_cache kmem_cache;
typedef struct mm_shrinker mm_shrinker;
typedef struct mm_page_counts{
	size_t total,free;
}mm_page_counts;
struct mm_struct;
typedef bool(*page_memory_reclaim_fn)(struct page*page,bool from_cache);
/*
 * The cache is opaque, so the type is complete enough to declare against as
 * soon as the typedef exists. Without this the three kmem_cache_* prototypes
 * below were gated on a macro nothing ever defined, so the dedicated cache
 * API was compiled but never visible to a caller.
 */
#define HAVE_kmem_cache

// largest allocation the buddy allocator serves is 2^(MAX_ORDER-1) pages
// (32 MiB: a 3200x2136 32-bit scanout needs one contiguous 27 MiB block)
#define MAX_ORDER 14

// page flags
#define PAGE_FLAG_FREE   BIT(0) // on a buddy free list, order is meaningful
#define PAGE_FLAG_SLAB   BIT(1) // backs a slab, cache and freelist are live
#define PAGE_FLAG_HEAD   BIT(2) // first page of a multi page allocation
#define PAGE_FLAG_VMALLOC BIT(3) // populated into the vmalloc window
#define PAGE_FLAG_FREE_TAIL BIT(4) // non-head page inside a free buddy block
#define PAGE_FLAG_PRIVATE_FILE_DIRTY BIT(8) // private file data may differ from backing
#define PAGE_FLAG_UNCACHED BIT(6) // retire cached aliases before allocator reuse
#define PAGE_FLAG_MIGRATING BIT(7) // a user page migration is in progress
#define PAGE_FLAG_FILECACHE BIT(9) // order-0 folio, including detached read pins

// properties survive allocation/free cycles
#define PAGE_PROP_HOTPLUG BIT(0) // dynamically added memory
#define PAGE_PROP_MANAGED BIT(1) // explicitly admitted to the buddy allocator

/* A slab page has at most 256 objects (the 16-byte cache class). */
#define PAGE_SLAB_BITMAP_WORDS 4

/*
 * Physical-allocation context.
 *
 * Ordinary callers may reclaim and, once that exists, invoke the OOM path.
 * A caller that cannot sleep or is itself reclaiming passes neither bit.  The
 * reserve bit is deliberately separate: it permits use of the minimum
 * watermark for forward progress, but does not make a blocking context safe.
 */
#define MM_ALLOC_RECLAIM BIT(0)
#define MM_ALLOC_OOM     BIT(1)
#define MM_ALLOC_RESERVE BIT(2)
#define MM_ALLOC_MOVABLE BIT(3)
#define MM_ALLOC_NOFS    BIT(4) // clean file reclaim only; skip shrinker callbacks
#define MM_ALLOC_NOIO    BIT(5) // also forbids reclaim I/O
#define MM_ALLOC_NORETRY BIT(6) // one direct pass; skip compaction and OOM
#define MM_ALLOC_DEFAULT (MM_ALLOC_RECLAIM|MM_ALLOC_OOM)

enum mm_watermark_level{
	MM_WMARK_MIN,
	MM_WMARK_LOW,
	MM_WMARK_HIGH,
};

#if defined(HAVE_list)&&defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&defined(HAVE_uintn_t)
struct page{
	// buddy free list, slab list, file LRU, or caller list
	list node;
	// physical frame number, also valid for dynamically registered memory
	uintn_t pfn;
	// immutable extent id shared by a contiguous metadata allocation
	uint32_t section_id;
	uint32_t properties;
	uint32_t flags;
	// how many references hold this page, 0 when free
	int32_t refcount;
	// buddy order while free, allocation order while PAGE_FLAG_HEAD
	uint8_t order;
	// immutable NUMA node and address-class identity, assigned on admission
	uint8_t zone;
	uint16_t nid;
	// slab: objects handed out
	uint16_t inuse;
	// slab: objects this page can hold
	uint16_t objects;
	uint16_t reserved16;
	union{
		struct{
			kmem_cache*cache;
			void*freelist;
			uint64_t slab_bitmap[PAGE_SLAB_BITMAP_WORDS];
		};
		struct{
			struct address_space*mapping;
			uint64_t index;
			unsigned long folio_flags;
			uint8_t lru_list;
			uint64_t buffer_generation;
			uint32_t buffer_valid,buffer_dirty;
			/* Deferred raw-write invalidation, one bit per sector. */
			uint32_t buffer_invalidate,buffer_invalidate_keep_dirty;
		};
	};
	// exclusive user mapping, NULL for kernel, free, or shared pages
	struct mm_struct*owner_mm;
	uintn_t owner_va;
	/* Physical-use accounting survives COW/shared aliases and owner_mm changes. */
	uint32_t user_mappings;
	uint32_t user_executable_mappings;
	uint32_t kernel_executable_mappings;
};
#define HAVE_page
#endif

#if defined(HAVE_list)&&defined(HAVE_size_t)&&defined(HAVE_bool)
struct mm_shrinker{
	list node;
	const char*name;
	size_t(*count)(void*private);
	size_t(*scan)(void*private,size_t target);
	void*private;
	bool registered;
};
#define HAVE_mm_shrinker

struct mm_page_watermarks{
	size_t min;
	size_t low;
	size_t high;
};
#define HAVE_mm_page_watermarks

typedef struct mm_page_pressure_snapshot{
	size_t free_pages;
	struct mm_page_watermarks watermarks;
	uint64_t generation;
	uint64_t observation;
}mm_page_pressure_snapshot;
#endif

#if defined(HAVE_page)&&defined(HAVE_size_t)&&defined(HAVE_uintn_t)

// kernel/mm/page_alloc: first boot extent and the covered PFN range
extern page*mem_map;
extern uintn_t mem_map_start_pfn;
extern uintn_t mem_map_end_pfn;

// kernel/mm/page_alloc: build boot extents, before any page is freed
extern void mm_page_init(void);

// kernel/mm/page_alloc.c: hand a physical range to the allocator
extern void mm_page_add_range(uintn_t phys,size_t len);

// kernel/mm/page_alloc.c: allocate 2^order contiguous pages, NULL on failure
extern page*alloc_pages(unsigned order);

// the same allocation with an explicit MM_ALLOC_* context
extern page*alloc_pages_flags(unsigned order,uint32_t flags);

// allocate a block whose final byte does not exceed max_phys
extern page*alloc_pages_below(unsigned order,uintn_t max_phys);

// allocate near nid, with distance fallback inside nodes carrying RAM
extern page*alloc_pages_node(int nid,unsigned order,uint32_t flags);

// allocate only from the intersection of allowed and memory-bearing nodes
extern page*alloc_pages_policy(
	unsigned order,uint32_t flags,const nodemask_t*allowed,bool strict
);
extern page*alloc_pages_policy_node(
	int nid,unsigned order,uint32_t flags,const nodemask_t*allowed,bool strict
);

// kernel/mm/page_alloc.c: release a block obtained from alloc_pages
extern void free_pages(page*p,unsigned order);

// kernel/mm/page_alloc.c: split a higher-order block into independent order-0 pages
extern void page_split(page*p,unsigned order);

/*
 * kernel/mm/page_alloc.c: reference counting for shared pages.
 *
 * A copy-on-write page is shared between address spaces with different locks,
 * so the count needs one of its own; these take it. page_ref_inc() refuses a
 * zero count, and page_ref_dec() returns the new value or -1 for an invalid
 * drop. The caller frees the page only when a valid drop reaches zero.
 */
extern int page_ref_inc(page*p);
extern int page_ref_dec(page*p);
extern int page_ref_read(page*p);

/*
 * The same for the pages of a run, a batch of them for each time the lock is
 * taken. page_share_run() counts one more user of each and forgets who had it
 * alone; it stops at a zero count and returns how many it counted.
 * page_drop_run() counts one out, mm having had them mapped from va on, and
 * leaves in pages only those that nobody uses any more, for the caller to free.
 */
extern size_t page_share_run(page*const*pages,size_t count);
extern void page_drop_run(page**pages,size_t count,struct mm_struct*mm,uintn_t va);

/* Exclusive user mapping metadata used by safe physical compaction. */
extern void page_owner_set(page*p,struct mm_struct*mm,uintn_t va);
extern void page_owner_clear(page*p,struct mm_struct*mm,uintn_t va);
extern bool page_owner_read(page*p,struct mm_struct**mm,uintn_t*va);
extern bool page_owner_peek(page*p,struct mm_struct**mm,uintn_t*va);
extern uint32_t page_user_mapping_count(page*p);

// kernel/mm/page_alloc.c: how many pages are free right now
extern size_t mm_page_free_count(void);

// kernel/mm/page_alloc.c: how many pages the allocator manages in total
extern size_t mm_page_total_count(void);

// kernel/mm/page_alloc.c: coherent total/free counters for one sample
extern void mm_page_counts_get(mm_page_counts*counts);

#ifdef CONFIG_FULL_SELFTEST
typedef void(*mm_page_counts_test_hook_fn)(void*data);
// arm a one-shot hook for the calling task; NULL unarms and waits for callers
extern void mm_page_counts_set_test_hook(mm_page_counts_test_hook_fn hook,void*data);
#endif

#if defined(HAVE_mm_page_watermarks)
// current min/low/high free-page reserves
extern void mm_page_watermarks_get(struct mm_page_watermarks*out);
// free pages and watermarks from one page-lock snapshot
extern void mm_page_pressure_snapshot_get(mm_page_pressure_snapshot*out);

// test whether a synthetic free count satisfies one watermark and order
extern bool mm_page_watermark_ok(
	size_t free,unsigned order,enum mm_watermark_level level,uint32_t flags
);
#endif

#if defined(HAVE_mm_shrinker)
// register a non-allocating reclaim callback; registrations are caller-owned
extern int mm_shrinker_register(mm_shrinker*shrinker);
extern void mm_shrinker_unregister(mm_shrinker*shrinker);

// run bounded direct reclaim without holding the buddy lock
extern size_t mm_direct_reclaim(size_t target,uint32_t alloc_flags);
#endif

/* High-order compaction handshake used by kernel/mm/vma.c. */
extern bool mm_page_compact_candidate(uintn_t start_pfn,unsigned order);
extern bool mm_page_compact_range_candidate(uintn_t start_pfn,size_t pages);
#define MM_COMPACT_EXACT_WAIT_MS 200U
extern bool mm_page_compact_range_isolate(uintn_t start_pfn,size_t pages,uint64_t wait_ms);
/* Migrate eligible private user pages while the allocator excludes this run.
 * The caller keeps the isolation until claim/finish or abort completes. */
extern int mm_compact_migrate_range(uintn_t start_pfn,size_t pages);
extern void mm_page_compact_abort(void);
extern page*mm_page_compact_finish(uintn_t start_pfn,unsigned order);

// migrate movable user pages and return an already allocated compacted block
extern page*mm_compact_alloc(unsigned order,uint32_t alloc_flags);

// kernel/mm/page_alloc.c: log every free list, for debugging
extern void mm_page_dump(void);

// kernel/mm/slab.c: create the size class caches, needs the page allocator
extern void mm_slab_init(void);

// kernel/mm/slab.c: object allocation, the backend of mm_mem_alloc
extern void*mm_slab_alloc(size_t size);
extern void*mm_slab_alloc_flags(size_t size,uint32_t alloc_flags);
extern void mm_slab_free(void*ptr);

// kernel/mm/slab.c: usable size of an allocation, for realloc
extern size_t mm_slab_size(void*ptr);

// kernel/mm/slab.c: what an allocation of size bytes would take
extern size_t mm_slab_alloc_size(size_t size);

// kernel/mm/slab.c: true once the caches exist
extern bool mm_slab_is_ready(void);

// kernel/mm/slab.c: log every cache
extern void mm_slab_dump(void);

#if defined(HAVE_kmem_cache)
// kernel/mm/slab.c: a dedicated cache for one fixed object size
extern kmem_cache*kmem_cache_create(const char*name,size_t size,size_t align);
extern void*kmem_cache_alloc(kmem_cache*cache);
extern void*kmem_cache_alloc_flags(kmem_cache*cache,uint32_t alloc_flags);
extern void kmem_cache_free(kmem_cache*cache,void*obj);
#endif

/*
 * Conversions. These are deliberately arithmetic: every page the allocator
 * owns is inside the linear map, so there is no need to walk page tables.
 */
header_func uintn_t page_to_pfn(page*p){
	return p?p->pfn:0;
}

extern page*mm_pfn_to_page(uintn_t pfn);

header_func page*pfn_to_page(uintn_t pfn){return mm_pfn_to_page(pfn);}

header_func uintn_t page_to_phys(page*p){
	return page_to_pfn(p)<<PAGE_SIZE_BITS;
}

header_func void*page_to_virt(page*p){
	return (void*)(page_to_phys(p)+VIRT_MEMORY_START);
}

header_func page*phys_to_page(uintn_t phys){
	return pfn_to_page(phys>>PAGE_SIZE_BITS);
}

// NULL when the address is not inside the linear map window
header_func page*virt_to_page(const void*virt){
	uintn_t v=(uintn_t)virt;
	if(unlikely(v<VIRT_MEMORY_START||v>=VIRT_MEMORY_END))return NULL;
	return pfn_to_page((v-VIRT_MEMORY_START)>>PAGE_SIZE_BITS);
}

// convenience wrappers, order 0
header_func page*alloc_page(void){
	return alloc_pages(0);
}

header_func void free_page(page*p){
	free_pages(p,0);
}
#endif

#if defined(HAVE_size_t)
// kernel/mm/early.c: boot pool over .setup.heap, used before the buddy exists
extern void mm_early_init(void);
extern void mm_early_reset(void);
extern void*mm_early_alloc(size_t size,size_t align);
extern void mm_early_free(void*ptr);
extern size_t mm_early_size_of(const void*ptr);
extern size_t mm_early_used(void);
extern size_t mm_early_total(void);
#if defined(HAVE_bool)
extern bool mm_early_owns(const void*ptr);
extern bool mm_early_is_ready(void);
#endif
#if defined(HAVE_uintn_t)
/*
 * kernel/mm/early.c: carve a physical range out of the memory map before the
 * page allocator exists, and mark it reserved so it never becomes heap.
 * Returns 0 on failure. This is what mem_map itself is allocated with.
 */
extern uintn_t mm_early_reserve_phys(const char*name,size_t size,size_t align);
extern uintn_t mm_early_try_reserve_phys(const char*name,size_t size,size_t align);
extern size_t mm_early_largest_phys(size_t align);
extern uintn_t mm_early_reserve_stretch(const char*name,size_t need,size_t unit,size_t*span);
extern bool mm_stretch_plan(uintn_t at,uintn_t end,size_t need,size_t unit,uintn_t*first,uintn_t*last);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
