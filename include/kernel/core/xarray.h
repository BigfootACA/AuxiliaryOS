/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORE_XARRAY_H
#define _KERNEL_CORE_XARRAY_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/rcupdate.h>

#ifdef __cplusplus
extern "C"{
#endif
struct xa_node;
struct xarray{
	spinlock xa_lock;
	struct xa_node*root;
#ifdef CONFIG_FULL_SELFTEST
	unsigned*test_mark_writes;
	bool test_fail_node;
#endif
};

enum xa_mark{XA_MARK_0,XA_MARK_1,XA_MARK_2,XA_PRESENT};

static inline void*xa_mk_value(uintptr_t value){return (void*)((value<<1)|1);}
static inline bool xa_is_value(const void*entry){return (uintptr_t)entry&1;}
static inline uintptr_t xa_to_value(const void*entry){return (uintptr_t)entry>>1;}

/* Zero-initialize the array. RCU protects the traversal, not entry lifetimes. */
extern void*xa_load(struct xarray*xa,uint64_t index);
/* Caller holds xa_lock across access to the entry. */
extern void*xa_load_locked(struct xarray*xa,uint64_t index);
extern int xa_insert(struct xarray*xa,uint64_t index,void*entry);
extern int xa_insert_flags(struct xarray*xa,uint64_t index,void*entry,uint32_t alloc_flags);
extern int xa_store(struct xarray*xa,uint64_t index,void*entry,void**old);
extern void*xa_erase(struct xarray*xa,uint64_t index);
extern void*xa_erase_if(struct xarray*xa,uint64_t index,void*expected);
extern void xa_set_mark(struct xarray*xa,uint64_t index,enum xa_mark mark);
extern void xa_clear_mark(struct xarray*xa,uint64_t index,enum xa_mark mark);
extern bool xa_get_mark(struct xarray*xa,uint64_t index,enum xa_mark mark);
extern void*xa_find(struct xarray*xa,uint64_t*index,uint64_t max,enum xa_mark filter);
/* Caller holds xa_lock across access to the entry. */
extern void*xa_erase_locked(struct xarray*xa,uint64_t index);
extern void*xa_find_locked(struct xarray*xa,uint64_t*index,uint64_t max,enum xa_mark filter);

#ifdef __cplusplus
}
#endif
#endif
