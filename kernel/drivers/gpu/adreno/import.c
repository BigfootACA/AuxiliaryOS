/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"gfx2d.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/soc/iommu.h>
#include<kernel/time/timer.h>

static uint64_t microseconds(void){
	uint64_t ticks=timer_read_tick(),frequency=timer_read_freq();
	return ticks/frequency*1000000U+(ticks%frequency)*1000000U/frequency;
}

#define ADRENO_L2_BLOCK_SIZE (2U*1024U*1024U)

static bool sg_large_phase(const dma_sg*sg,size_t count,size_t*phase){
	size_t offset=0;
	for(size_t i=0;i<count;i++){
		uint64_t addr=sg[i].addr,rem=addr&(ADRENO_L2_BLOCK_SIZE-1U);
		uint64_t lead=rem?ADRENO_L2_BLOCK_SIZE-rem:0;
		if(sg[i].len>=lead+ADRENO_L2_BLOCK_SIZE){
			size_t p=(offset+(size_t)lead)&(ADRENO_L2_BLOCK_SIZE-1U);
			*phase=p?ADRENO_L2_BLOCK_SIZE-p:0;
			return true;
		}
		offset+=sg[i].len;
	}
	return false;
}

static int find_iova_cursor(adreno_gfx_imports*imports,uint64_t*cursor,
	uint64_t first,uint64_t last,size_t span,uint64_t align,uint64_t*out){
	uint64_t start=*cursor;
	int error;
	if(start<first||start>last)start=first;
	error=iommu_find_iova_aligned_device(imports->dev,start,last,span,align,out);
	if(error==ENOSPC&&start!=first){
		if(imports->profile)imports->timing.wraps++;
		error=iommu_find_iova_aligned_device(imports->dev,first,last,span,align,out);
	}
	return error;
}

/*
 * Page tables are not freed while the context lives, and each 2 MiB of addresses ever used keeps one: go round a
 * window of them instead of the whole range, which is taken only when the window is full.
 */
#define ADRENO_IOVA_WINDOW (4ULL<<30)

static int find_iova_in(adreno_gfx_imports*imports,uint64_t first,uint64_t last,
	size_t span,const dma_sg*sg,size_t count,uint64_t*out,bool*used_large,uint64_t*large_base){
	size_t phase=0;
	bool split=last>first&&last-first>=(uint64_t)ADRENO_L2_BLOCK_SIZE*256U;
	uint64_t large_first=split?round_up(first+(last-first)/4U,(uint64_t)ADRENO_L2_BLOCK_SIZE):first;
	*used_large=false;
	*large_base=large_first;
	/* Keep 2 MiB-aligned imports out of L2 slots already populated with L3 tables. */
	if(sg_large_phase(sg,count,&phase)&&span<=SIZE_MAX-phase){
		uint64_t base=0;
		int error=find_iova_cursor(imports,&imports->next_large_iova,large_first,last,
			span+phase,ADRENO_L2_BLOCK_SIZE,&base);
		if(!error){
			*out=base+phase;
			*used_large=true;
			return 0;
		}
	}
	if(split&&large_first>first){
		int error=find_iova_cursor(imports,&imports->next_iova,first,large_first-1U,
			span,PAGE_SIZE,out);
		if(!error)return 0;
	}
	return find_iova_cursor(imports,&imports->next_iova,first,last,span,PAGE_SIZE,out);
}

static int find_iova(adreno_gfx_imports*imports,uint64_t first,uint64_t last,
	size_t span,const dma_sg*sg,size_t count,uint64_t*out,bool*used_large,uint64_t*large_base){
	uint64_t window=imports->window?:ADRENO_IOVA_WINDOW;
	if(last>first&&last-first>=window){
		int error=find_iova_in(imports,first,first+window-1U,span,sg,count,out,used_large,large_base);
		if(error!=ENOSPC)return error;
	}
	return find_iova_in(imports,first,last,span,sg,count,out,used_large,large_base);
}

static bool release(adreno_gfx_imports*imports,adreno_gfx_mapping*mapping,uint32_t retired){
	uint32_t fence = __atomic_load_n(&mapping->fence, __ATOMIC_ACQUIRE);

	if (fence > retired)
		return false;
	while(mapping->mapped){
		uint64_t address=mapping->base+mapping->span-mapping->mapped;
		size_t done=iommu_unmap_device(imports->dev,address,mapping->mapped);
		if(!done||done>mapping->mapped){
			if (!mapping->failed)
				dev_warn(imports->dev,
					 "import IOMMU retirement deferred at fence %u",
					 fence);
			mapping->failed=true;
			return false;
		}
		mapping->mapped-=done;
	}
	if(!mapping->storage)for(size_t i=0;i<mapping->npages;i++)
		if(page_ref_dec(mapping->pages[i])==0)free_page(mapping->pages[i]);
	free(mapping->pages);
	dma_buffer_put(mapping->storage);
	free(mapping);
	return true;
}

void adreno_gfx_import_use(adreno_gfx_mapping*mapping,uint32_t fence){
	uint32_t prev = __atomic_load_n(&mapping->fence, __ATOMIC_RELAXED);

	while (fence > prev) {
		if (__atomic_compare_exchange_n(&mapping->fence, &prev, fence,
						true, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
			break;
	}
}

void adreno_gfx_import_close(adreno_gfx_imports*imports,adreno_gfx_mapping*mapping){
	mapping->next=imports->retired;
	imports->retired=mapping;
}

int adreno_gfx_import_reap(adreno_gfx_imports*imports,uint32_t retired){
	adreno_gfx_mapping**at=&imports->retired;
	while(*at){
		adreno_gfx_mapping*mapping=*at,*next=mapping->next;
		if(release(imports,mapping,retired))*at=next;
		else at=&mapping->next;
	}
	return imports->retired?EBUSY:0;
}

bool adreno_gfx_import_busy(const adreno_gfx_imports*imports){
	for(adreno_gfx_mapping*m=imports->retired;m;m=m->next)if(m->failed)return true;
	return false;
}

int adreno_gfx_import_map(adreno_gfx_imports*imports,gfx_bo*bo,bool write,
	uint64_t first,uint64_t last,adreno_gfx_mapping**out){
	adreno_gfx_mapping*mapping;
	dma_sg*sg;
	size_t count=0;
	iommu_map_stats stats={0};
	uint64_t begin,allocated,pinned,found,prepared,freed,large_base=first;
	bool used_large=false;
	int error=0;
	const char*stage="pin";
	if(!imports||!imports->dev||!bo||!out)return EINVAL;
	*out=NULL;
	if(!bo->backing_valid||!bo->pages||!bo->npages||
		bo->npages!=round_up(bo->offset%PAGE_SIZE+bo->size,PAGE_SIZE)/PAGE_SIZE)return ENOTSUP;
	begin=imports->profile?microseconds():0;
	if(!(mapping=zalloc(sizeof(*mapping))))return ENOMEM;
	if(!(mapping->pages=calloc(bo->npages,sizeof(*mapping->pages)))||
		!(sg=calloc(bo->npages,sizeof(*sg)))){
		free(mapping->pages);free(mapping);return ENOMEM;
	}
	allocated=imports->profile?microseconds():0;
	mapping->span=bo->npages*PAGE_SIZE;
	mapping->storage=bo->dma;
	dma_buffer_get(mapping->storage);
	/* DMA storage pins the allocation, including compound-page tails. */
	for(size_t i=0;i<bo->npages;i++){
		page*p=bo->pages[i];
		if(!p||(!mapping->storage&&page_ref_inc(p)<=0)){error=EFAULT;break;}
		mapping->pages[mapping->npages++]=p;
		uint64_t physical=page_to_phys(p);
		if(count&&sg[count-1].addr+sg[count-1].len==physical)sg[count-1].len+=PAGE_SIZE;
		else sg[count++]=(dma_sg){.addr=physical,.len=PAGE_SIZE};
	}
	mapping->sg_count=count;
	pinned=imports->profile?microseconds():0;
	if(!error){
		stage="find-iova";
		error=find_iova(imports,first,last,mapping->span,sg,count,
			&mapping->base,&used_large,&large_base);
	}
	found=imports->profile?microseconds():0;
	if(!imports->coherent_valid){
		imports->coherent=dma_is_coherent(imports->dev);
		imports->coherent_valid=true;
	}
	prepared=imports->profile?microseconds():0;
	if(!error){
		unsigned prot=IOMMU_READ|(write?IOMMU_WRITE:0)|IOMMU_NOEXEC|
			(imports->coherent?IOMMU_CACHE:0);
		stage="map";
		error=iommu_map_sg_device(imports->dev,mapping->base,sg,count,
			prot,&mapping->mapped,imports->profile?&stats:NULL);
	}
	freed=imports->profile?microseconds():0;
	free(sg);
	if(imports->profile){
		uint64_t end=microseconds(),total=end-begin;
		imports->timing.calls++,imports->timing.failures+=error!=0;
		imports->timing.pages+=mapping->npages,imports->timing.sgs+=count;
		imports->timing.alloc_us+=allocated-begin,imports->timing.pin_us+=pinned-allocated;
		imports->timing.find_us+=found-pinned;
		imports->timing.coherence_us+=prepared-found;
		imports->timing.validate_us+=stats.validate_us,imports->timing.snapshot_us+=stats.snapshot_us;
		imports->timing.map_us+=stats.map_us,imports->timing.flush_us+=stats.flush_us;
		imports->timing.release_us+=stats.release_us,imports->timing.free_us+=end-freed;
		imports->timing.total_us+=total,imports->timing.max_us=MAX(imports->timing.max_us,total);
	}
	if(error){
		dev_err(imports->dev,"import %s: %s pages %zu SG %zu IOVA %#"FMT_H64" span %zu mapped %zu",
			stage,strerror(error),bo->npages,count,mapping->base,mapping->span,mapping->mapped);
		mapping->span=mapping->mapped;
		adreno_gfx_import_close(imports,mapping);
		return error;
	}
	mapping->iova=mapping->base+bo->offset%PAGE_SIZE;
	if(used_large){
		uint64_t end=mapping->span>UINT64_MAX-mapping->base?last:mapping->base+mapping->span;
		imports->next_large_iova=(end>last||end>UINT64_MAX-(ADRENO_L2_BLOCK_SIZE-1U))?
			large_base:round_up(end,(uint64_t)ADRENO_L2_BLOCK_SIZE);
	}else{
		imports->next_iova=mapping->span>UINT64_MAX-mapping->base?first:mapping->base+mapping->span;
	}
	*out=mapping;
	return 0;
}
