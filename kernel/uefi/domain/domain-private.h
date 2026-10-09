/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_PRIVATE_H
#define KERNEL_UEFI_DOMAIN_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned.h>
#include<kernel/firmware/efi-domain.h>
#include<efi/efi_types.h>
#include<kernel/mm/inventory.h>

typedef enum efi_allocation_source{
	EFI_ALLOCATION_FREE,
	EFI_ALLOCATION_PAGES,
	EFI_ALLOCATION_POOL,
	EFI_ALLOCATION_OWNED,
}efi_allocation_source;

typedef struct efi_page_record{
	efi_allocation_source source;
	efi_memory_type type;
	uint32_t prot;
	size_t first;
	size_t length;
}efi_page_record;

typedef struct efi_domain_variable{
	list node;
	efi_variable_item item;
}efi_domain_variable;

struct efi_domain{
	list registry;
	list inventory;
	unsigned refs;
	uint64_t id;
	uint64_t generation;
	efi_domain_state state;
	efi_execution_level execution;
	mutex lock;
	mutex protocol_lock;
	mutex variable_lock;
	list*protocols;
	list*variables;
	size_t variable_bytes;
	uint32_t monotonic_count;
	size_t protocol_count;
	mm_struct*mm;
	mm_pinned_region*memory;
	efi_page_record*records;
	size_t pages;
	size_t free_pages;
	uint64_t memory_generation;
	list*images;
	size_t active;
	bool registered;
	bool inventoried;
	uintn_t tables;
	uintn_t stubs;
	size_t configuration_count;
	efi_guid configuration_guids[16];
	uintn_t configuration_addresses[16];
};

extern bool efi_allocation_type_valid(efi_memory_type type);
extern void efi_variables_clear(efi_domain*domain);
extern void efi_domain_begin_abort(efi_domain*domain);
extern void efi_inventory_add(efi_domain*domain);
extern void efi_inventory_remove(efi_domain*domain);
extern void efi_inventory_lock(void);
extern void efi_inventory_unlock(void);
extern bool efi_inventory_description(efi_domain*viewer,uintn_t physical,efi_memory_descriptor*descriptor);
extern uint32_t efi_allocation_prot(efi_memory_type type);
extern efi_status efi_allocate_locked(
	efi_domain*domain,efi_allocate_type allocation,efi_memory_type type,size_t pages,
	efi_allocation_source source,uint32_t prot,uintn_t*address
);

#endif
