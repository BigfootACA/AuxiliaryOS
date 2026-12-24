/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * User address spaces
 *
 * A user process owns an mm_struct: its own TTBR0 page table plus the list of
 * regions that describe what is supposed to be mapped where. The page table
 * is the hardware's view and the region list is the kernel's; the fault
 * handler is what keeps them in agreement, populating a page only once the
 * process actually touches it.
 *
 */

#ifndef _KERNEL_VMA_H
#define _KERNEL_VMA_H
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/types.h>
#include<list.h>
#include<avltree.h>
#include<hashmap.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/pinned.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct vm_area vm_area;
typedef struct mm_struct mm_struct;
typedef struct mempolicy mempolicy_t;
struct mm_notifier;

// where a user process lives, the whole of the TTBR0 half
#define VIRT_USER_START UL(0x00010000)
#if __SIZEOF_POINTER__ == 4
#define VIRT_USER_END        UL(0x80000000)
#define VIRT_USER_STACK_TOP  VIRT_USER_END
#define VIRT_USER_MMAP_BASE  UL(0x40000000)
#elif defined(__x86_64__)
#define VIRT_USER_END        UL(0x0000800000000000)
#define VIRT_USER_STACK_TOP  VIRT_USER_END
#define VIRT_USER_MMAP_BASE  UL(0x0000400000000000)
#elif defined(__riscv)&&defined(__riscv_xlen)&&__riscv_xlen==64
/* Sv39 gives user mode the lower 256 GiB; bit 38 and above are kernel. */
#define VIRT_USER_END        (UL(1)<<38)
#define VIRT_USER_STACK_TOP  VIRT_USER_END
#define VIRT_USER_MMAP_BASE  UL(0x0000001000000000)
#elif __SIZEOF_POINTER__ == 8
#define VIRT_USER_END        (BITMASK(PHY_ADDR_BITS)+1)
// the default stack sits just below the top of the user address space
#define VIRT_USER_STACK_TOP  ULL(0x0000800000000000)
// where mmap hands out addresses when the caller does not care
#define VIRT_USER_MMAP_BASE  ULL(0x0000400000000000)
#else
#error unsupported word size
#endif
#define VIRT_USER_STACK_SIZE SIZE_1MB

// region protection, matches the PROT_* a user passes to mmap
#define VM_READ  BIT(0)
#define VM_WRITE BIT(1)
#define VM_EXEC  BIT(2)

// region kind
#define VM_PRIVATE   BIT(8)  // writes stay private to this address space
#define VM_SHARED    BIT(9)  // writes go through to the backing object
#define VM_ANON      BIT(10) // no backing file, starts as zeroes
#define VM_GROWSDOWN BIT(11) // a stack, may extend downwards on fault
#define VM_FIXED     BIT(12) // the caller demanded this exact address

/*
 * The region's pages are shared copy-on-write with another address space.
 * They are mapped read only in every sharer regardless of prot, so the first
 * write takes a permission fault and gets a private copy.
 */
#define VM_COW       BIT(13)
/* Direct shared file mapping without a managed struct page. */
#define VM_PFNMAP    BIT(14)
/* Referenced physical backing; never COW, swap, migrate or move with mremap. */
#define VM_PINNED    BIT(15)
/* Internal derived mappings retain reusable metadata when invalidated. */
#define VM_PINNED_CACHE BIT(16)
/*
 * A shared region handed out read only, which mprotect may not make
 * writable: a file opened without write access, or a buffer the kernel
 * writes and trusts nobody else to, such as an IPC receive pool.
 */
#define VM_NOWRITE   BIT(17)
/* mlock: the region's present pages stay resident and are not migrated. */
#define VM_LOCKED    BIT(18)
/* madvise(MADV_DONTFORK): the region is absent from a forked child. */
#define VM_DONTFORK  BIT(19)
/* madvise(MADV_WIPEONFORK): the child starts with a zero-filled region. */
#define VM_WIPEONFORK BIT(20)
/* A file mapped through a noexec mount cannot gain execute permission. */
#define VM_NOEXEC BIT(21)
/*
 * A private view whose contents belong to the credentials that made it:
 * changing the effective ids replaces it with zero-filled anonymous
 * memory at the same address, so the new credentials cannot read it.
 */
#define VM_CRED_REVOKE BIT(22)
/* Kernel-owned mappings cannot opt into inheritance with MADV_DOFORK. */
#define VM_DONTFORK_LOCKED BIT(23)
/* A driver validated the VMA's whole extent and disallows growth. */
#define VM_NOEXPAND BIT(24)
/* Trusted receive pools require a fresh authorized mapping in each process. */
#define VM_NOINHERIT BIT(25)

// PROT_* and MAP_* as userspace passes them to mmap
#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#if defined(HAVE_list)&&defined(HAVE_uintn_t)&&defined(HAVE_off_t)&&defined(HAVE_file)
struct vm_area{
	list node;
	/* Reverse mapping link for managed file page-cache mappings. */
	list file_node;
	struct mm_struct*file_mm;
	avl_node index;
	// page aligned, end is exclusive
	uintn_t start;
	uintn_t end;
	uint32_t prot;
	uint32_t flags;
	// NULL for an anonymous region, otherwise a reference is held
	file*backing;
	off_t offset;
	mm_pinned_region*pinned;
	// NULL inherits the task's default policy
	mempolicy_t*mempolicy;
};
#define HAVE_vm_area

#if defined(HAVE_spinlock)
struct mm_struct{
	/* Linkage in the address-space registry used for mapping invalidation. */
	list registry;
	/* Published for mapping invalidation; set under mm_registry_lock. */
	bool registered;
	/* Stable order for operations that must lock several address spaces. */
	uint64_t id;
	void *security;
	/*
	 * The TTBR0 root, a kernel pointer; the hardware gets its physical
	 * form. Declared through an incomplete struct so that a caller does
	 * not have to pull the arch mmu header in just to hold an mm.
	 */
	struct mmu_table*root;
	// regions, kept sorted by start address
	list*areas;
	/* Ordered lookup and neighbor discovery; protected by lock. */
	avl_root area_index;
	/* Single-page translation cache regions, keyed by page and kept out of
	 * the sorted list and its index: a derived cache may hold many thousands. */
	hashmap cache_areas;
	/* Pointer hints only, under lock; bounds/protection remain live. */
	vm_area*lookup_areas[2];
	spinlock lock;
	/* Serializes exec commits among threads sharing this address space. */
	mutex exec_lock;
	/* Serializes credential checks with VM_CRED_REVOKE replacement. */
	spinlock cred_lock;
	int refcnt;
	/* Object-only holds do not postpone release of the source page tables. */
	unsigned object_refs;
	bool released;
	struct mm_notifier*notifiers;
	uint64_t notifier_sequence;
	// program break, protected by lock
	uintn_t brk_start;
	uintn_t brk_end;
	/* Loader-maintained ELF bounds exported through /proc/<pid>/stat. */
	uintn_t start_code;
	uintn_t end_code;
	uintn_t start_data;
	uintn_t end_data;
	uintn_t arg_start;
	uintn_t arg_end;
	uintn_t env_start;
	uintn_t env_end;
	// where the initial stack was placed
	uintn_t stack_top;
	// initial user stack pointer recorded after argv/envp setup
	uintn_t start_stack;
	// how many pages this address space currently has mapped
	size_t mapped_pages;
	/* O(1) virtual-memory and resident-page accounting for procfs. */
	size_t total_vm;
	size_t locked_vm;
	size_t pinned_vm;
	size_t data_vm;
	size_t stack_vm;
	size_t exec_vm;
	size_t lib_vm;
	size_t rss_anon_pages;
	size_t rss_file_pages;
	size_t rss_shmem_pages;
	/* High-water values are retained in pages for Linux task_mem(). */
	size_t hiwater_vm;
	size_t hiwater_rss;
#ifdef CONFIG_MM_SELFTEST
	size_t clone_walk_steps;
	size_t clone_exec_synced;
	size_t lock_validation_steps;
#endif
#ifdef CONFIG_SCHED_SELFTEST
	void(*futex_test_prefault)(struct mm_struct*,uintn_t,void*);
	void(*futex_test_prepared)(struct mm_struct*,void*);
	void*futex_test_data;
#endif
	/* Advances on every map, unmap and protection change. */
	uint64_t map_generation;
	// anonymous pages currently held in the bounded swap backend
	size_t swapped_pages;
	// scheduler has stopped every user of this address space for reclaim
	bool reclaiming;
	// one OOM event already selected this shared address space
	bool oom_victim;
	bool nondumpable;
	file_read_guard*exec_guard;
	/* MCL_FUTURE: regions mapped later are born locked. */
	bool lock_future;
	/* MCL_ONFAULT: those regions lock their pages as they are faulted. */
	bool lock_future_onfault;
};
#define HAVE_mm_struct
#endif
#endif

#if defined(HAVE_mm_struct)

// kernel/mm/vma.c: create an empty address space with its own page table
extern mm_struct*mm_new(void);
extern mm_struct*mm_ref(mm_struct*mm);
extern void mm_unref(mm_struct*mm);
extern bool mm_object_get(mm_struct*mm);
extern void mm_object_put(mm_struct*mm);

// kernel/mm/vma.c: make mm the address space of the calling cpu
extern void mm_activate(mm_struct*mm);

// kernel/mm/vma.c: drop back to a kernel only address space
extern void mm_deactivate(void);

// kernel/mm/vma.c: the region covering addr, or NULL
extern vm_area*mm_find_area(mm_struct*mm,uintn_t addr);
/* The caller holds mm->lock; the result must not outlive that lock. */
extern vm_area*mm_find_area_locked(mm_struct*mm,uintn_t addr);

/*
 * kernel/mm/vma.c: declare a region. Nothing is mapped: the pages are
 * allocated by the fault handler when the process first touches them.
 */
extern int mm_map_area(
	mm_struct*mm,
	uintn_t start,
	size_t len,
	uint32_t prot,
	uint32_t flags,
	file*backing,
	off_t offset
);
/* Move the program break without replacing another VMA. */
extern uintn_t mm_adjust_brk(mm_struct*mm,uintn_t address);

/* Choose/insert under mm->lock; VM_FIXED requires the exact hint, no replace. */
extern int mm_map_area_unmapped(mm_struct*mm,uintn_t hint,size_t len,
	uint32_t prot,uint32_t flags,file*backing,off_t offset,uintn_t*address);
/* Reserve a free range for a driver map_user to replace in place. */
extern int mm_map_area_unmapped_reserved(mm_struct*mm,uintn_t hint,size_t len,
	uint32_t prot,uint32_t flags,file*backing,off_t offset,uintn_t*address);

// kernel/mm/vma.c: remove a range, splitting regions that only partly overlap
extern int mm_unmap_area(mm_struct*mm,uintn_t start,size_t len);

/* Replace every VM_CRED_REVOKE view with zeroes at the same address. */
extern int mm_revoke_cred_mappings(mm_struct*mm);
#ifdef CONFIG_MM_SELFTEST
/* Force credential revoke callers through their failure handling in tests. */
extern void mm_revoke_cred_test_set_error(int error);
#else
static inline void mm_revoke_cred_test_set_error(int error){(void)error;}
#endif
/* Release unmapped areas; callers must hold no mm lock across this. */
extern void mm_release_deferred_areas(vm_area*areas);

// kernel/mm/vma.c: map one page of a region, used by the fault handler
extern int mm_populate_page(mm_struct*mm,vm_area*area,uintn_t addr);
extern int mm_populate_user(mm_struct*mm,uintn_t addr);
/* Validate and fault one page for user access without changing its contents. */
extern int mm_fault_in_user(mm_struct*mm,uintn_t addr,bool write);

/*
 * kernel/mm/vma.c: copy bytes into a user region, allocating pages as it
 * goes. The ELF loader uses this to place segment contents before the
 * process runs, when there is no fault handler context to rely on.
 *
 * It is the kernel's own, and writes whatever the region's protection:
 * read-only and executable ones too. Never for an address a caller gave,
 * which mm_copy_to_user is for.
 */
extern int mm_write_user(mm_struct*mm,uintn_t addr,const void*src,size_t len);

// kernel/mm/vma.c: zero a user range, allocating pages as it goes; the kernel's own, as mm_write_user
extern int mm_zero_user(mm_struct*mm,uintn_t addr,size_t len);

/*
 * kernel/mm/vma.c: copy across the user boundary. Both go through the
 * kernel's mapping of the underlying page rather than dereferencing the user
 * pointer, so a bad pointer is EFAULT rather than a fault inside the kernel.
 */
extern int mm_copy_from_user(mm_struct*mm,void*dst,uintn_t src,size_t len);
/* Read only already-present user pages; missing pages return EAGAIN. */
extern int mm_copy_from_user_nofault(
	mm_struct*mm,void*dst,uintn_t src,size_t len
);
/* The caller holds mm->lock. */
extern int mm_copy_from_user_nofault_locked(
	mm_struct*mm,void*dst,uintn_t src,size_t len
);
/* Copy the actual mapped RX view, bypassing logical exec-format access hooks. */
extern int mm_copy_from_executable(mm_struct*mm,void*dst,uintn_t src,size_t len);
extern int mm_copy_to_user(mm_struct*mm,uintn_t dst,const void*src,size_t len);
extern int mm_copy_str_from_user(mm_struct*mm,char*dst,uintn_t src,size_t len);

// kernel/mm/vma.c: log every region
extern void mm_dump(mm_struct*mm);

/*
 * kernel/mm/vma.c: duplicate an address space for fork.
 *
 * Private regions are shared copy-on-write: the pages are mapped read only
 * in both parent and child and their reference counts bumped, so the first
 * write on either side takes a permission fault and gets its own copy.
 */
extern mm_struct*mm_clone(mm_struct*src);

// kernel/mm/vma.c: give a copy-on-write page its own copy, for the fault path
extern int mm_break_cow(mm_struct*mm,vm_area*area,uintn_t addr);

// kernel/mm/vma.c: change the protection of an existing range
extern int mm_protect_area(mm_struct*mm,uintn_t start,size_t len,uint32_t prot);
#ifdef CONFIG_FULL_SELFTEST
extern void mm_mprotect_test_set_drop_error(int error);
#endif

/* Release present pages while keeping the regions themselves. */
extern int mm_discard_area(mm_struct*mm,uintn_t start,size_t len);
/* Set or clear VM_LOCKED, faulting pages in when locking. */
extern int mm_lock_area(
	mm_struct*mm,uintn_t start,size_t len,bool lock,bool populate
);
/* Fault every page of a mapped range in without changing its lock state. */
extern int mm_populate_area(mm_struct*mm,uintn_t start,size_t len);
extern int mm_lock_all(
	mm_struct*mm,bool current,bool future,bool lock,bool onfault
);
/* Pages in locked regions, over a range, and the address space's total. */
extern size_t mm_locked_pages(mm_struct*mm);
extern size_t mm_locked_pages_in_range(
	mm_struct*mm,uintn_t start,size_t len
);
extern size_t mm_virtual_pages(mm_struct*mm);
extern void mm_vma_refresh_exec_stats(mm_struct*mm);
/* Precheck and apply MCL_FUTURE to a range mapped by a driver. */
extern int mm_future_lock_check(mm_struct*mm,size_t len);
extern int mm_future_lock_area(mm_struct*mm,uintn_t start,size_t len);
/* Residency of each page in vec, as mincore(2) reports it. */
extern int mm_mincore_pages(
	mm_struct*mm,uintn_t start,size_t len,unsigned char*vec
);

// kernel/mm/vma.c: move a mapping, growing or shrinking it
extern uintn_t mm_remap_area(
	mm_struct*mm,
	uintn_t old_addr,size_t old_len,
	size_t new_len,bool may_move
);

// kernel/mm/vma.c: how many pages this address space has mapped
extern size_t mm_mapped_pages(mm_struct*mm);

// move one exclusive user mapping to another physical page
extern int mm_migrate_user_page(mm_struct*mm,uintn_t addr);
extern int mm_migrate_user_page_to(
	mm_struct*mm,uintn_t addr,int nid,bool allow_shared
);
extern int mm_snapshot_refs(mm_struct***out,size_t*count);
extern int mm_page_nid(mm_struct*mm,uintn_t address,unsigned*nid,bool populate);
extern int mm_next_mapped_page(mm_struct*mm,uintn_t cursor,uintn_t*address,int*nid);
extern int mm_next_mapped_page_stats(mm_struct*mm,uintn_t cursor,uintn_t end,
	uintn_t*address,int*nid,uint32_t*flags,uint32_t*mapcount);
extern int mm_mapped_page_stats(mm_struct*mm,uintn_t address,
	uint32_t*flags,uint32_t*mapcount);

#if defined(HAVE_file)
typedef bool(*mm_file_mapping_match_fn)(const file*fo,const void*data);
typedef bool(*mm_file_mapping_area_match_fn)(
	const file*fo,const vm_area*area,const void*data
);
/* Drop mapped PTEs so future accesses ask the backing file for storage again. */
extern size_t mm_invalidate_file_mappings(
	mm_file_mapping_match_fn match,const void*data
);
extern size_t mm_invalidate_file_mappings_if(
	mm_file_mapping_match_fn match,mm_file_mapping_area_match_fn area_match,
	const void*data
);
extern size_t mm_invalidate_private_file_mappings_after(mm_file_mapping_match_fn match,const void*data,uint64_t offset);
extern size_t mm_invalidate_private_file_mappings_after_if(
	mm_file_mapping_match_fn match,mm_file_mapping_area_match_fn area_match,
	const void*data,uint64_t offset
);
#endif

#if defined(HAVE_fault_info)
// kernel/mm/vma.c: resolve a fault against the current address space
extern bool mm_user_fault(fault_info*fi);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
