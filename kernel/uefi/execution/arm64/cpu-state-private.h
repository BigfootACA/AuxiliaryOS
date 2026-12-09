/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_ARM64_CPU_STATE_PRIVATE_H
#define KERNEL_UEFI_ARM64_CPU_STATE_PRIVATE_H

#include"cpu-state.h"
#include"../../domain/domain-private.h"
#include"../../domain/attachment.h"
#include"../../domain/memory-region.h"
#include<kernel/mm/mmio.h>
#include<reference/current_el.h>
#include<platform.h>
#include<arch/arm64/mmu-upper.h>
#include<hashmap.h>

#define EFI_ARM64_TABLE_CHUNK_PAGES 16U
#define EFI_ARM64_TABLE_ENTRIES 512U
#define EFI_ARM64_TABLE_PAGE_SHIFT 12U
#define EFI_ARM64_TABLE_ADDRESS UINT64_C(0x0000fffffffff000)
#define EFI_ARM64_TABLE_VALID UINT64_C(1)
#define EFI_ARM64_TABLE_NEXT UINT64_C(2)
#define EFI_ARM64_TABLE_AF (UINT64_C(1)<<10)
#define EFI_ARM64_TABLE_RO (UINT64_C(1)<<7)
#define EFI_ARM64_TABLE_PXN (UINT64_C(1)<<53)
#define EFI_ARM64_TABLE_UXN (UINT64_C(1)<<54)
#define EFI_ARM64_TABLE_ATTR (UINT64_C(3)<<8)
/*
 * The firmware MAIR, as UEFI maps memory types on AArch64: attribute 0 is
 * Normal write-back (WB), 1 Device-nGnRnE (UC), 2 Normal non-cacheable (WC),
 * 3 Normal write-through (WT).
 */
#define EFI_ARM64_FIRMWARE_MAIR UINT64_C(0xbb4400ff)
#define EFI_ARM64_TABLE_MAIR_DEVICE (UINT64_C(1)<<2)
#define EFI_ARM64_TABLE_MAIR_NC (UINT64_C(2)<<2)
#define EFI_ARM64_TABLE_MAIR_WT (UINT64_C(3)<<2)
#define EFI_ARM64_TABLE_DEVICE EFI_ARM64_TABLE_MAIR_DEVICE

#define EFI_ARM64_DEVICE_WINDOWS 8U

typedef struct efi_arm64_device_window{
	uint64_t base;
	uint64_t size;
}efi_arm64_device_window;

typedef struct efi_arm64_table_page{
	list node;
	uint64_t physical;
	uint64_t*data;
	efi_memory_region*region;
}efi_arm64_table_page;

typedef struct efi_arm64_table_chunk{
	list node;
	efi_memory_region*region;
	unsigned used;
	efi_arm64_table_page pages[EFI_ARM64_TABLE_CHUNK_PAGES];
}efi_arm64_table_chunk;

typedef struct efi_arm64_patch_site efi_arm64_patch_site;
typedef struct efi_arm64_patch_page efi_arm64_patch_page;
typedef struct efi_serial_window efi_serial_window;

typedef struct efi_arm64_cpu_state{
	efi_domain_attachment attachment;
	efi_domain*domain;
	struct efi_arm64_cpu_state*warning_owner;
	mutex lock;
	spinlock translation_lock;
	wait_queue translation_idle;
	unsigned translation_runs;
	arm64_stage1_state translation;
	uint64_t initial[ARM64_STAGE1_REGISTER_COUNT];
	uint64_t mapping_generation;
	/* Domain cache_generation the tables were last built for. */
	uint64_t mapping_cache_generation;
	/* A live entry changed since the last TLB invalidation. */
	bool tlb_stale;
	/* The EL1 guest VM running these tables, looked up before each
	 * rebuild; it is held out while live entries change. */
	struct virt_vm*guest_vm;
	bool guests_held;
	/* EL2 TLB invalidations issued for these tables (self tests). */
	uint64_t el2_tlb_flushes;
	uint64_t root;
	list*chunks;
	hashmap table_index;
	size_t table_available;
	mm_struct*native_mm;
	arm64_mmu_upper_space*native_upper;
	list*upper_pages;
	hashmap upper_index;
	bool native_active;
	int native_error;
	bool sealed;
	bool mmu_warned;
	bool mmu_write_notified;
	bool mmu_pending;
	/* Patched instruction sites; read without locks by the fast trap. */
	efi_arm64_patch_site*patch_sites;
	unsigned patch_site_count;
	efi_arm64_patch_page*patch_pages;
	unsigned patch_page_count;
	bool patch_full;
	/* The host serial port the loader drives, emulated over its TTY. */
	efi_serial_window*serial;
	/* Registers firmware drives itself, identity-mapped as Device memory
	 * like UEFI's own map: a native loader's console, a debug port the
	 * host has handed over. Page aligned, disjoint, in no order. */
	efi_arm64_device_window device_windows[EFI_ARM64_DEVICE_WINDOWS];
	unsigned device_window_count;
	/* mm_phy_map_generation() the windows were last validated against. */
	uint64_t device_map_generation;
}efi_arm64_cpu_state;

/* Caller holds the lifecycle/CPU/domain mutexes used by cpu_begin/end. */
static inline bool efi_arm64_cpu_unchanged_writes_allowed(const efi_arm64_cpu_state*state){
	return state&&state->warning_owner&&state->warning_owner->mmu_warned&&state->warning_owner->mmu_write_notified&&state->mmu_pending;
}

static inline arm64_stage1_level efi_arm64_translation_level(const efi_arm64_cpu_state*state){
	return state->translation.regime==ARM64_STAGE1_REGIME_EL2?ARM64_STAGE1_EL2:ARM64_STAGE1_EL1;
}

/* Caller retains the Runtime lifecycle lock through use of the result. */
extern efi_arm64_cpu_state*efi_arm64_cpu_find_level(efi_domain*domain,arm64_stage1_level level);
extern efi_arm64_cpu_state*efi_arm64_cpu_image_state(struct efi_execution*image);
/* Lifecycle/CPU locks serialize table ownership and index publication.
 * Grow allocates outside domain/VMA locks; allocate/pointer use owned pages. */
extern int efi_arm64_table_grow(efi_arm64_cpu_state*state);
extern uint64_t efi_arm64_table_allocate(efi_arm64_cpu_state*state);
extern uint64_t*efi_arm64_table_pointer(efi_arm64_cpu_state*state,uint64_t address);
extern void efi_arm64_table_release(efi_arm64_cpu_state*state);
extern int efi_arm64_table_refresh(efi_arm64_cpu_state*state);
/* The tables' current leaf for address, as they stand: no rebuild first. */
extern bool efi_arm64_cpu_peek_leaf(efi_domain*domain,arm64_stage1_level level,uint64_t address,uint64_t*descriptor);
/* The Runtime's EL1 guest VM, if any. Sleeps: not under the domain lock. */
extern struct virt_vm*efi_el1_firmware_vm(efi_domain*domain);
/* Under lifecycle_lock: maps [base,base+size), rounded out to pages, identity
 * as Device memory for firmware, once running firmware has stopped. Adding
 * a window already present succeeds; EINVAL past the identity range, EPERM
 * over non-MMIO memory, EBUSY if it partly overlaps another window, ENOSPC
 * when all windows are in use.
 * Removal takes the exact range that was added. */
extern int efi_arm64_cpu_map_device_locked(efi_domain*domain,uint64_t base,uint64_t size);
extern int efi_arm64_cpu_unmap_device_locked(efi_domain*domain,uint64_t base,uint64_t size);
/* Whether a window still lies only in MMIO or holes of the physical map. */
/* *generation, when given, is the physical map generation it was checked at. */
extern bool efi_arm64_device_window_valid(const efi_arm64_device_window*window,uint64_t*generation);
/* The caller retains lifecycle, CPU and domain locks as in cpu_begin/end.
 * Only immutable object-owned table chunks use their retained backing;
 * every other descriptor still needs current physical VMA authorization. */
extern int efi_arm64_table_read_locked(void*context,uint64_t address,void*data,size_t size);
/* Reject every guest-owned table, even when its current contents are valid.
 * The caller holds cpu_begin locks and retains a run lease through use. */
extern int efi_arm64_table_read_immutable_locked(void*context,uint64_t address,void*data,size_t size);
extern bool efi_arm64_cpu_vector_restore_allowed_locked(efi_arm64_cpu_state*state,uint64_t vector);
extern const arm64_stage1_physical_ops efi_arm64_physical_ops;
extern int efi_arm64_cpu_begin(efi_domain*domain,efi_arm64_cpu_state**state);
extern int efi_arm64_cpu_begin_level(efi_domain*domain,arm64_stage1_level level,efi_arm64_cpu_state**state);
extern void efi_arm64_cpu_end(efi_arm64_cpu_state*state);
/* One lifecycle transaction; lower-before-upper CPU lock order, then domain.
 * Acquire both run leases before end_pair, never separately after end. */
extern int efi_arm64_cpu_begin_pair(efi_domain*domain,efi_arm64_cpu_state**lower,efi_arm64_cpu_state**upper);
extern void efi_arm64_cpu_end_pair(efi_arm64_cpu_state*lower,efi_arm64_cpu_state*upper);
/* Acquire under cpu_begin's mutexes; release needs none of those mutexes.
 * Translation-register writers drain these leases before publishing changes. */
extern void efi_arm64_cpu_run_acquire_locked(efi_arm64_cpu_state*state);
extern void efi_arm64_cpu_run_release(efi_arm64_cpu_state*state);
extern int efi_arm64_native_clear_locked(efi_arm64_cpu_state*state);
extern int efi_arm64_native_invalidate_locked(efi_arm64_cpu_state*state);
extern int efi_arm64_native_seed_locked(efi_arm64_cpu_state*state,const cpu_context_aarch64*frame);
extern int efi_arm64_native_map_locked(efi_arm64_cpu_state*state,uint64_t address,arm64_stage1_access access,arm64_stage1_translation*fault);
extern int efi_arm64_physical_copy(efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,bool write);
extern int efi_arm64_physical_instruction(efi_arm64_cpu_state*state,uint64_t address,uint32_t*instruction);
/* Under cpu_begin: the original backing of a patched code page for data
 * access, and the shadow that host views map for execution. */
extern mm_pinned_region*efi_arm64_patch_original(efi_arm64_cpu_state*state,uintn_t address,size_t*offset,uint32_t*prot);
extern mm_pinned_region*efi_arm64_patch_shadow(efi_arm64_cpu_state*state,uintn_t page);
/* True when area is a patched code page's shadow, which still stands for the
 * identity mapping of its original page; prot receives the original access. */
extern bool efi_arm64_patch_identity_locked(efi_arm64_cpu_state*state,const vm_area*area,uint32_t*prot);
extern void efi_arm64_patch_release_locked(efi_arm64_cpu_state*state);
extern void efi_arm64_patch_flush_locked(efi_arm64_cpu_state*state);
/* domain->lock is held: reverts the patched pages handed out again. */
extern void efi_arm64_patch_reused_locked(efi_arm64_cpu_state*state,uintn_t physical,size_t pages);
extern void efi_arm64_serial_release_locked(efi_arm64_cpu_state*state);
extern int efi_arm64_upper_map_locked(efi_arm64_cpu_state*state,uint64_t virtual,uint64_t physical,uint32_t permissions);
extern int efi_arm64_upper_clear_locked(efi_arm64_cpu_state*state);
extern int efi_arm64_upper_invalidate_locked(efi_arm64_cpu_state*state);
extern void efi_arm64_upper_release_locked(efi_arm64_cpu_state*state);
extern int efi_arm64_upper_fetch(efi_arm64_cpu_state*state,uint64_t address,uint32_t*instruction);
extern int efi_arm64_physical_compare_exchange(
	efi_arm64_cpu_state*state,uint64_t address,size_t size,void*expected,const void*desired,bool*exchanged
);
extern int efi_arm64_physical_elements(
	efi_arm64_cpu_state*state,uint64_t address,void*buffer,size_t size,
	unsigned element_size,unsigned element_offset,bool write
);
extern int efi_arm64_emulate_memory_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame);
extern int efi_arm64_emulate_atomic_locked(efi_arm64_cpu_state*state,cpu_context_aarch64*frame);
extern mm_pinned_region*efi_arm64_physical_pin(efi_arm64_cpu_state*state,uintn_t address,size_t*offset,uint32_t*prot);

#endif
