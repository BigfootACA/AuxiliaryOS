/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_USER_MEMORY_H
#define KERNEL_VIRT_USER_MEMORY_H

#include<kernel/virt/vm.h>

struct mm_struct;
typedef struct virt_user_memory virt_user_memory;

typedef struct virt_user_region{
	uint64_t guest;
	uintn_t user;
	size_t size;
	unsigned access;
}virt_user_region;

/* A VMM source owner retains the VM and subscribes to its creating mm.
 * Unref stops and drains the VM before detaching MM invalidation. VMM/vCPU
 * file wrappers retain this owner for the entire execution lifetime. */
extern virt_user_memory*virt_user_memory_create(struct mm_struct*mm,virt_vm*vm);
extern virt_user_memory*virt_user_memory_ref(virt_user_memory*source);
extern void virt_user_memory_unref(virt_user_memory*source);
extern bool virt_user_memory_matches_mm(virt_user_memory*source,const struct mm_struct*mm);
/* Size zero removes a slot. Normal anonymous and managed file mappings are
 * pinned directly, including scatter pages and writable private CoW. */
extern int virt_user_memory_set_slot(virt_user_memory*source,unsigned id,uint64_t guest,uintn_t user,size_t size,unsigned access);
extern int virt_user_memory_refresh(virt_user_memory*source);
/* Register metadata without touching/faulting the source address range. */
extern int virt_user_memory_define_slot(virt_user_memory*source,unsigned id,const virt_user_region*region);
extern int virt_user_memory_lookup(virt_user_memory*source,uint64_t address,virt_user_region*region);
extern int virt_user_memory_get_slot(virt_user_memory*source,unsigned id,virt_user_region*region);

#endif
