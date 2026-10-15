/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIRT_MEMORY_H
#define KERNEL_VIRT_MEMORY_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/mm/pinned.h>
#include<kernel/mm/user-pages.h>

/* Default initial snapshot size and the current KVM UAPI slot limit. */
#define VIRT_MEMORY_SLOT_COUNT 64
#define VIRT_MEMORY_MIN_IPA_BITS 32
#define VIRT_MEMORY_MAX_IPA_BITS 52

typedef struct virt_memory virt_memory;
typedef struct virt_memory_view virt_memory_view;

typedef enum virt_memory_access{
	VIRT_MEMORY_READ=1U<<0,
	VIRT_MEMORY_WRITE=1U<<1,
	VIRT_MEMORY_EXECUTE=1U<<2,
}virt_memory_access;

typedef struct virt_memory_slot{
	uint64_t address;
	size_t size;
	size_t offset;
	unsigned access;
	mm_pinned_region*backing;
	mm_user_pages*user_pages;
}virt_memory_slot;

/* Callers retain the memory object across concurrent updates and destruction. */
extern virt_memory*virt_memory_create(unsigned ipa_bits);
extern virt_memory*virt_memory_ref(virt_memory*memory);
extern void virt_memory_unref(virt_memory*memory);
/* Updates retain backing and publish atomically. EAGAIN means another writer
 * won publication; every failure leaves the current view unchanged. */
extern int virt_memory_set_slot(virt_memory*memory,unsigned id,const virt_memory_slot*slot);
extern int virt_memory_remove_slot(virt_memory*memory,unsigned id);

/* A view is immutable. Its slots and translations borrow backing references
 * until the view's final release, including after slot removal/VM destruction.
 * Publishing a view does not switch running vCPUs or invalidate engine TLBs. */
extern virt_memory_view*virt_memory_acquire(virt_memory*memory);
extern virt_memory_view*virt_memory_view_ref(virt_memory_view*view);
extern void virt_memory_view_unref(virt_memory_view*view);
extern uint64_t virt_memory_view_generation(const virt_memory_view*view);
extern unsigned virt_memory_view_ipa_bits(const virt_memory_view*view);
extern unsigned virt_memory_view_slot_count(const virt_memory_view*view);
extern int virt_memory_view_slot(const virt_memory_view*view,unsigned id,virt_memory_slot*slot);
/* Prepare a new owned snapshot without publishing it. NULL removes a slot.
 * The caller can install hardware translations before publishing the view. */
extern virt_memory_view*virt_memory_view_replace(const virt_memory_view*view,unsigned id,const virt_memory_slot*slot);
extern virt_memory_view*virt_memory_view_clone(const virt_memory_view*view);
/* Internal producers may grow snapshots beyond the default/UAPI slot count.
 * Shrinking cannot discard live backing; old snapshots and rights stay intact. */
extern virt_memory_view*virt_memory_view_resize(const virt_memory_view*view,unsigned slots);
extern int virt_memory_translate(const virt_memory_view*view,uint64_t address,size_t size,unsigned access,uintn_t*physical);
extern bool virt_memory_view_valid(const virt_memory_view*view);
/* Raw owned frames remain available for cache retirement after revocation. */
extern int virt_memory_slot_page(const virt_memory_slot*slot,size_t offset,uintn_t*physical);
extern unsigned virt_memory_slot_access(const virt_memory_slot*slot,size_t offset);

#endif
