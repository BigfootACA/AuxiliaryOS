/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_CORE_GFP_H
#define _KERNEL_CORE_GFP_H
#include<defines.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mm/page.h>

typedef unsigned gfp_t;
#define GFP_KERNEL 0U
#define GFP_ATOMIC 1U

static inline void*kmalloc(size_t size,gfp_t flags){
	if(!(flags&GFP_ATOMIC)||!mm_slab_is_ready())return malloc(size);
	/* Atomic callers must not enter reclaim or OOM handling. */
	if(size>SIZE_MAX-PAGE_SIZE)return NULL;
	return mm_slab_alloc_flags(size,0);
}
#endif
