/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_GFX2D_H
#define KERNEL_DRIVERS_GPU_ADRENO_GFX2D_H

#include<kernel/interaction/display/gfx2d.h>
#include<kernel/mm/cache.h>
#include<kernel/soc/dma.h>

typedef struct adreno_gfx_cache_plan{
	cache_range*read,*write,*clean;
	size_t reads,writes,cleans;
}adreno_gfx_cache_plan;

extern int adreno_gfx_cache_plan_build(const gfx2d_binding*ops,size_t count,adreno_gfx_cache_plan*plan);
extern void adreno_gfx_cache_plan_free(adreno_gfx_cache_plan*plan);

#endif
