/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"gfx2d.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/soc/iommu.h>

static bool release(adreno_gfx_imports*imports,adreno_gfx_mapping*mapping,uint32_t retired){
	if(mapping->fence>retired)return false;
	while(mapping->mapped){
		uint64_t address=mapping->base+mapping->span-mapping->mapped;
		size_t done=iommu_unmap_device(imports->dev,address,mapping->mapped);
		if(!done||done>mapping->mapped){
			if(!mapping->failed)dev_warn(imports->dev,"import IOMMU retirement deferred at fence %u",mapping->fence);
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
	if(fence>mapping->fence)mapping->fence=fence;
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
	int error=0;
	const char*stage="pin";
	if(!imports||!imports->dev||!bo||!out)return EINVAL;
	*out=NULL;
	if(!bo->backing_valid||!bo->pages||!bo->npages||
		bo->npages!=round_up(bo->offset%PAGE_SIZE+bo->size,PAGE_SIZE)/PAGE_SIZE)return ENOTSUP;
	if(!(mapping=zalloc(sizeof(*mapping))))return ENOMEM;
	if(!(mapping->pages=calloc(bo->npages,sizeof(*mapping->pages)))||
		!(sg=calloc(bo->npages,sizeof(*sg)))){
		free(mapping->pages);free(mapping);return ENOMEM;
	}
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
	if(!error){
		stage="find-iova";
		error=iommu_find_iova_device(imports->dev,first,last,mapping->span,&mapping->base);
	}
	if(!error){
		stage="map";
		error=iommu_map_sg_device(imports->dev,mapping->base,sg,count,
			IOMMU_READ|(write?IOMMU_WRITE:0)|IOMMU_NOEXEC|(dma_is_coherent(imports->dev)?IOMMU_CACHE:0),
			&mapping->mapped,NULL);
	}
	free(sg);
	if(error){
		dev_err(imports->dev,"import %s: %s pages %zu SG %zu IOVA %#"FMT_H64" span %zu mapped %zu",
			stage,strerror(error),bo->npages,count,mapping->base,mapping->span,mapping->mapped);
		mapping->span=mapping->mapped;
		adreno_gfx_import_close(imports,mapping);
		return error;
	}
	mapping->iova=mapping->base+bo->offset%PAGE_SIZE;
	*out=mapping;
	return 0;
}
