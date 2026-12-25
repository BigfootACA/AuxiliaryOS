/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_GFX2D_H
#define KERNEL_DRIVERS_GPU_ADRENO_GFX2D_H

#include<kernel/interaction/display/gfx2d.h>
#include<kernel/mm/cache.h>
#include<kernel/soc/dma.h>

typedef struct adreno_gfx_mapping{
	struct adreno_gfx_mapping*next;
	dma_addr_t iova,base;
	size_t span,mapped,sg_count,npages;
	page**pages;
	dma_buffer_view*storage;
	uint32_t fence;
	bool profiled,failed;
}adreno_gfx_mapping;

typedef struct adreno_gfx_imports{
	device*dev;
	adreno_gfx_mapping*retired;
	uint64_t next_iova;
	uint64_t next_large_iova;
	/* the addresses tried first, from the bottom of the range; 0 for the usual size */
	uint64_t window;
	bool profile,coherent,coherent_valid;
	struct{
		uint64_t calls,failures,pages,sgs,wraps;
		uint64_t alloc_us,pin_us,find_us,coherence_us,validate_us,snapshot_us,map_us,flush_us;
		uint64_t release_us,free_us,total_us,max_us;
	}timing;
}adreno_gfx_imports;

extern int adreno_gfx_import_map(adreno_gfx_imports*imports,gfx_bo*bo,bool write,
	uint64_t first,uint64_t last,adreno_gfx_mapping**out);
extern void adreno_gfx_import_use(adreno_gfx_mapping*mapping,uint32_t fence);
extern void adreno_gfx_import_close(adreno_gfx_imports*imports,adreno_gfx_mapping*mapping);
extern int adreno_gfx_import_reap(adreno_gfx_imports*imports,uint32_t retired);
extern bool adreno_gfx_import_busy(const adreno_gfx_imports*imports);

typedef struct adreno_gfx_cache_plan{
	cache_range*read,*write,*clean;
	size_t reads,writes,cleans;
}adreno_gfx_cache_plan;

extern int adreno_gfx_cache_plan_build(const gfx2d_binding*ops,size_t count,adreno_gfx_cache_plan*plan);
extern void adreno_gfx_cache_plan_free(adreno_gfx_cache_plan*plan);

#endif
