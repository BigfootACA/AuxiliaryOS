/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Bounded anonymous-page swap storage
 *
 */

#ifndef _KERNEL_SWAP_H
#define _KERNEL_SWAP_H
#include<stdbool.h>
#include<stddef.h>
#include<kernel/task/cgroup.h>
#ifdef __cplusplus
extern "C"{
#endif
struct cgroup;

#define MM_RECLAIM_FILE BIT(0)
#define MM_RECLAIM_SWAP BIT(1)

extern int mm_file_cache_store(
	void*owner,size_t index,const void*data,struct cgroup*cg,
	void(*owner_put)(void*)
);
extern bool mm_file_cache_peek(void*owner,size_t index,struct cgroup**origin);
extern bool mm_file_cache_take(void*owner,size_t index,void*data);
/* A file cut short inside a page that is put away: the rest of it reads as zeroes from then on. */
extern void mm_file_cache_zero_tail(void*owner,size_t index,size_t from);
extern void mm_file_cache_discard(void*owner,size_t index);
extern void mm_file_cache_discard_owner(void*owner);
extern void mm_file_cache_reparent_cgroup(struct cgroup*from,struct cgroup*to);

#if defined(HAVE_mm_struct)&&defined(HAVE_uintn_t)&&defined(HAVE_size_t)&&defined(HAVE_bool)
extern size_t mm_swap_capacity(void);
extern size_t mm_swap_used(void);
extern bool mm_swap_contains(mm_struct*mm,uintn_t va);
extern int mm_swap_store(mm_struct*mm,uintn_t va,const void*page_data);
extern int mm_swap_store_cgroup(
	mm_struct*mm,uintn_t va,const void*page_data,struct cgroup*cg
);
extern int mm_swap_store_cgroup_kind(
	mm_struct*mm,uintn_t va,const void*page_data,struct cgroup*cg,
	enum cgroup_memory_kind kind
);
extern int mm_swap_read(mm_struct*mm,uintn_t va,void*page_data);
extern struct cgroup*mm_swap_origin(mm_struct*mm,uintn_t va);
extern struct cgroup*mm_swap_origin_kind(
	mm_struct*mm,uintn_t va,enum cgroup_memory_kind*kind
);
extern void mm_swap_reparent_cgroup(struct cgroup*from,struct cgroup*to);
extern bool mm_swap_discard(mm_struct*mm,uintn_t va);
// every page of mm swapped out from [start, end) let go of: how many
extern size_t mm_swap_discard_range(mm_struct*mm,uintn_t start,uintn_t end);
extern void mm_swap_drop_mm(mm_struct*mm);
extern int mm_swap_clone_page(mm_struct*src,mm_struct*dst,uintn_t va);
/*
 * Every page of src swapped out from [start, end) copied for dst, in one
 * look through the slots: how many, or a negative errno when the slots
 * ran out, those copied staying dst's.
 */
extern int mm_swap_clone_range(mm_struct*src,mm_struct*dst,uintn_t start,uintn_t end);
extern bool mm_swap_move(mm_struct*mm,uintn_t from,uintn_t to);

/* Reclaim resident pages from one address space; caller keeps it inactive. */
extern size_t mm_reclaim_address_space(mm_struct*mm,size_t target,uint32_t modes);
extern size_t mm_reclaim_address_space_cgroup(
	mm_struct*mm,size_t target,uint32_t modes,struct cgroup*cg
);
#ifdef CONFIG_MM_SELFTEST
/* Runs for each page taken out of a mapping, before its owner is asked to drop it. */
extern void mm_reclaim_test_set_unmapped_hook(void(*hook)(struct page*p));
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
