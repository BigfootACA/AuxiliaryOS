/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_MEMORY_ARENA_H
#define KERNEL_UEFI_DOMAIN_MEMORY_ARENA_H

#include"domain-private.h"
#include<kernel/mm/page.h>

#define EFI_ARENA_RECORDS_PER_CHUNK (PAGE_SIZE/sizeof(efi_page_record))
#define EFI_ARENA_GROWTH_PAGES 256U
/* Free host RAM is offered to a loader in blocks of this size. */
#define EFI_ARENA_BLOCK_SIZE (UINT64_C(2)*0x100000)
/* Tests building independent adjacent arenas turn the block claim off. */
extern bool efi_arena_block_claim;
/* Test knob: the Nth (1-based) run adoption of a block claim fails as if out of memory. */
extern unsigned efi_arena_adopt_fail_at;
/* Test hook: a run of a block claim failed to be adopted and has just been released. */
typedef enum efi_arena_claim_stage{
	EFI_ARENA_CLAIM_ADOPT_FAILED,
}efi_arena_claim_stage;
extern void(*efi_arena_claim_hook)(efi_arena_claim_stage stage);
enum efi_arena_claim_range_stage {
	EFI_ARENA_CLAIM_RANGE_TAKEN,
	EFI_ARENA_CLAIM_RANGE_RETURNED,
};
extern void (*efi_arena_claim_range_hook)(
	enum efi_arena_claim_range_stage stage, uintn_t physical, size_t pages
);
/* Test-only fault: report one claimed range as returned twice. */
extern unsigned int efi_arena_claim_double_return;
/* Test knob: the next run claims fail to get their bookkeeping. */
extern unsigned efi_arena_claim_faults;

typedef struct efi_memory_arena{
	list node;
	mm_pinned_region*memory;
	efi_page_record**chunks;
	size_t chunk_count;
	size_t pages;
	size_t free_pages;
	/* Successful publication retains conventional storage until teardown. */
	bool retained;
}efi_memory_arena;

typedef struct efi_arena_view{
	efi_domain*domain;
	efi_memory_arena*extra;
	mm_pinned_region*memory;
	size_t pages;
	size_t*free_pages;
}efi_arena_view;

/* Views and records require domain->lock for allocation, inventory_lock for
 * snapshots. A view's backing remains owned until its arena is detached. */
extern void efi_arena_primary(efi_domain*domain,efi_arena_view*view);
extern void efi_arena_extra(efi_domain*domain,efi_memory_arena*arena,efi_arena_view*view);
extern efi_page_record*efi_arena_record(const efi_arena_view*view,size_t index);
extern bool efi_arena_find_locked(efi_domain*domain,uintn_t address,efi_arena_view*view);
extern bool efi_arena_free_range(const efi_arena_view*view,size_t first,size_t pages);
extern efi_status efi_arena_grow_locked(
	efi_domain*domain,efi_allocate_type allocation,size_t pages,uintn_t address,
	uint32_t prot,uint32_t maximum,efi_arena_view*view
);
extern void efi_arenas_discard_empty_locked(efi_domain*domain);
extern int efi_arenas_revoke_locked(efi_domain*domain);
extern void efi_arenas_clear(efi_domain*domain);
extern efi_page_record*efi_pool_record_locked(efi_domain*domain,uintn_t address);
extern efi_status efi_allocate_address_locked(
	efi_domain*domain,efi_memory_type type,size_t pages,uint32_t prot,uintn_t address
);
extern void efi_allocation_publish_locked(
	const efi_arena_view*view,size_t first,size_t pages,
	efi_allocation_source source,efi_memory_type type,uint32_t prot
);

#endif
