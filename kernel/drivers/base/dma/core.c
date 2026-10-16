/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#include "dma-private.h"

spinlock dma_devices_lock=spinlock_initiator;
dma_device*dma_devices;

typedef struct dma_iommu_page dma_iommu_page;
typedef struct dma_iommu_batch dma_iommu_batch;
typedef struct dma_coherent_mapping dma_coherent_mapping;
struct dma_iommu_page{
	device*dev;
	uint64_t iova;
	uint64_t paddr;
	unsigned prot;
	unsigned refs;
	/* Provider callbacks run outside dma_iommu_lock.  A transitional entry
	 * reserves this IOVA so another mapper cannot install it concurrently. */
	bool changing;
	dma_iommu_batch*batch;
	dma_iommu_page*next;
};

struct dma_iommu_batch{
	size_t live;
	dma_iommu_page pages[];
};

struct dma_coherent_mapping{
	device*dev;
	void*cpu;
	void*backing;
	dma_addr_t dma;
	size_t size;
	/* Both hardware-coherent RAM and uncached aliases need only ordering. */
	bool cpu_coherent;
	dma_coherent_mapping*next;
};

static spinlock dma_iommu_lock=spinlock_initiator;
static dma_iommu_page*dma_iommu_pages;
static spinlock dma_coherent_lock=spinlock_initiator;
static dma_coherent_mapping*dma_coherent_mappings;

static bool range_contains(uint64_t base,size_t span,uint64_t at,size_t size);

bool dma_device_has_mappings(device*dev){
	dma_coherent_mapping*mapping;
	dma_iommu_page*page;
	uintn_t flags;
	bool found=false;
	if(!dev)return false;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(mapping=dma_coherent_mappings;mapping;mapping=mapping->next)
		if(mapping->dev==dev){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(found)return true;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(page=dma_iommu_pages;page;page=page->next)
		if(page->dev==dev){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return found;
}

int dma_handoff_check_coverage(bool(*covered)(device*dev,void*context),void*context){
	if(!covered)return EINVAL;
	int error=0;
	uintn_t flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(dma_coherent_mapping*m=dma_coherent_mappings;m;m=m->next){
		if(m->dev&&!covered(m->dev,context)){
			error=ENOTSUP;
			break;
		}
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(error)return error;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next){
		if(p->dev&&!covered(p->dev,context)){
			error=ENOTSUP;
			break;
		}
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return error;
}

bool dma_is_coherent_allocation(device*dev,dma_addr_t dma,size_t size){
	dma_coherent_mapping*mapping;
	uintn_t flags;
	bool found=false;
	if(!dev||!size)return false;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(mapping=dma_coherent_mappings;mapping;mapping=mapping->next)
		if(mapping->dev==dev&&range_contains(mapping->dma,mapping->size,dma,size)){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	return found;
}

static uint64_t dma_streaming_mask(device*dev){
	return dev&&dev->dma_mask?dev->dma_mask:UINT64_MAX;
}

static uint64_t dma_coherent_mask(device*dev){
	return dev&&dev->coherent_dma_mask?dev->coherent_dma_mask:UINT64_MAX;
}

int dma_set_mask(device*dev,uint64_t mask){
	if(unlikely(!dev||!mask))return EINVAL;
	dev->dma_mask=mask;
	return 0;
}

int dma_set_coherent_mask(device*dev,uint64_t mask){
	if(unlikely(!dev||!mask))return EINVAL;
	dev->coherent_dma_mask=mask;
	return 0;
}

int dma_set_mask_and_coherent(device*dev,uint64_t mask){
	int r;
	if((r=dma_set_mask(dev,mask))!=0)return r;
	return dma_set_coherent_mask(dev,mask);
}

static bool range_contains(uint64_t base,size_t span,uint64_t at,size_t size){
	if(!span||!size||at<base)return false;
	return at-base<span&&size-1<span-(at-base);
}

static bool dma_coherent_cpu_range(device*dev,const void*cpu,size_t size){
	dma_coherent_mapping*m;
	uintn_t flags;
	bool found=false;
	if(!cpu||!size)return false;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(m=dma_coherent_mappings;m;m=m->next)if(m->cpu_coherent&&m->dev==dev&&range_contains((uintn_t)m->cpu,m->size,(uintn_t)cpu,size)){
		found=true;
		break;
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	return found;
}

static bool dma_coherent_dma_range(device*dev,dma_addr_t dma,size_t size){
	dma_coherent_mapping*m;
	uintn_t flags;
	bool found=false;
	if(!size)return false;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(m=dma_coherent_mappings;m;m=m->next)if(m->cpu_coherent&&m->dev==dev&&range_contains(m->dma,m->size,dma,size)){
		found=true;
		break;
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	return found;
}

static dma_iommu_page**dma_iommu_find_locked(device*dev,uint64_t iova){
	dma_iommu_page**at;
	for(at=&dma_iommu_pages;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(*at)->iova==iova)break;
	return at;
}

static void dma_iommu_page_free(dma_iommu_page*page){
	dma_iommu_batch*batch;
	if(!page)return;
	if(!(batch=page->batch)){
		free(page);
		return;
	}
	if(__atomic_sub_fetch(&batch->live,1U,__ATOMIC_ACQ_REL)==0)free(batch);
}

static int dma_iommu_map_page(
	device*dev,uint64_t iova,uint64_t paddr,unsigned prot
){
	dma_iommu_page**at,*page,*allocated=NULL;
	uintn_t flags;
	int r;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		at=dma_iommu_find_locked(dev,iova);
		if((page=*at)){
			if(page->changing){
				spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
				cpu_relax();
				continue;
			}
			if(page->paddr!=paddr)r=EBUSY;
			else if(page->refs==UINT_MAX)r=EOVERFLOW;
			else page->refs++,r=0;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			free(allocated);
			return r;
		}
		if(!allocated){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			if(unlikely(!(allocated=zalloc(sizeof(*allocated)))))return ENOMEM;
			continue;
		}
		page=allocated,allocated=NULL;
		page->dev=dev,page->iova=iova,page->paddr=paddr;
		page->prot=prot,page->refs=1,page->changing=true;
		page->next=dma_iommu_pages,dma_iommu_pages=page;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		break;
	}

	/* Page-table allocation and provider-specific invalidation may allocate or
	 * wait.  The reservation above keeps the IOVA exclusive without carrying a
	 * spinlock through those callbacks. */
	r=iommu_map_device(dev,iova,paddr,PAGE_SIZE,prot);
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	at=dma_iommu_find_locked(dev,iova);
	if(WARN_ON(*at!=page))r=r?:EFAULT;
	if(*at==page){
		if(r)*at=page->next;
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(r)dma_iommu_page_free(page);
	return r;
}

static bool dma_iommu_unmap_page(device*dev,uint64_t iova){
	dma_iommu_page**at,*page;
	uintn_t flags;
	bool unmapped;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		at=dma_iommu_find_locked(dev,iova);
		if(!(page=*at)){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return false;
		}
		if(page->changing){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			cpu_relax();
			continue;
		}
		if(page->refs>1){
			page->refs--;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return true;
		}
		page->changing=true;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		break;
	}

	unmapped=iommu_unmap_device(dev,iova,PAGE_SIZE)==PAGE_SIZE;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	at=dma_iommu_find_locked(dev,iova);
	if(WARN_ON(*at!=page))unmapped=false;
	if(*at==page){
		if(unmapped)*at=page->next;
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(unmapped)dma_iommu_page_free(page);
	return unmapped;
}

int dma_shutdown_unmap(device*dev){
	if(!dev||!__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))return EPERM;
	for(;;){
		dma_iommu_page*page=NULL;
		uintn_t flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next)if(p->dev==dev){
			page=p;
			break;
		}
		if(!page){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return 0;
		}
		if(page->changing){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return EBUSY;
		}
		page->changing=true;
		uint64_t iova=page->iova;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		bool removed=iommu_unmap_device(dev,iova,PAGE_SIZE)==PAGE_SIZE;
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		dma_iommu_page**at=dma_iommu_find_locked(dev,iova);
		if(*at!=page)removed=false;
		if(*at==page){
			if(removed)*at=page->next;
			else page->changing=false;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(!removed)return EIO;
		dma_iommu_page_free(page);
	}
}

static bool dma_iommu_range_available_locked(device*dev,uint64_t start,size_t count){
	for(size_t index=0;index<count;index++)
		if(*dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE))return false;
	return true;
}

static void dma_iommu_batch_link_locked(
	dma_iommu_batch*batch,device*dev,uint64_t start,unsigned prot,size_t count
){
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=&batch->pages[index];
		page->dev=dev;
		page->iova=start+(uint64_t)index*PAGE_SIZE;
		page->paddr=page->iova;
		page->prot=prot;
		page->refs=1;
		page->changing=true;
		page->batch=batch;
		page->next=dma_iommu_pages;
		dma_iommu_pages=page;
	}
}

static int dma_iommu_map_batch(device*dev,uint64_t start,size_t size,unsigned prot,bool*used){
	dma_iommu_batch*batch;
	size_t count=size/PAGE_SIZE;
	size_t bytes;
	uintn_t flags;
	bool intact=true;
	int r;
	*used=false;
	if(count>(SIZE_MAX-sizeof(*batch))/sizeof(batch->pages[0]))return EOVERFLOW;
	bytes=sizeof(*batch)+count*sizeof(batch->pages[0]);
	if(unlikely(!(batch=zalloc(bytes))))return 0;
	batch->live=count;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	if(!dma_iommu_range_available_locked(dev,start,count)){
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		free(batch);
		return 0;
	}
	dma_iommu_batch_link_locked(batch,dev,start,prot,count);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	*used=true;
	r=iommu_map_device(dev,start,start,size,prot);
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=&batch->pages[index];
		dma_iommu_page**at=dma_iommu_find_locked(dev,page->iova);
		if(WARN_ON(*at!=page)){
			intact=false;
			continue;
		}
		if(r)*at=page->next;
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(r&&intact)free(batch);
	return r;
}

static bool dma_iommu_unmap_batch(device*dev,uint64_t start,size_t size){
	dma_iommu_batch*batch=NULL;
	size_t count=size/PAGE_SIZE;
	size_t unmapped;
	uintn_t flags;
	bool eligible=true;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=*dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		if(!page||page->changing||page->refs!=1U||!page->batch||(batch&&page->batch!=batch)){
			eligible=false;
			break;
		}
		batch=page->batch;
	}
	if(eligible&&batch&&__atomic_load_n(&batch->live,__ATOMIC_ACQUIRE)!=count)eligible=false;
	if(eligible)for(size_t index=0;index<count;index++){
		dma_iommu_page*page=*dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		page->changing=true;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(!eligible)return false;
	unmapped=iommu_unmap_device(dev,start,size);
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page**at=dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		dma_iommu_page*page=*at;
		if(WARN_ON(!page||page->batch!=batch))continue;
		if(unmapped==size)*at=page->next;
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(unmapped==size)free(batch);
	else WARN_ON(true);
	return true;
}

static int dma_iommu_map_range(device*dev,uint64_t paddr,size_t size){
	uint64_t start,last,iova,mapped_end;
	size_t mapped_size;
	unsigned prot=IOMMU_READ|IOMMU_WRITE|IOMMU_NOEXEC;
	bool batched;
	int r=0;
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev))return 0;
	if(unlikely(!size||paddr>UINT64_MAX-(size-1)))return EOVERFLOW;
	start=round_down(paddr,PAGE_SIZE);
	last=round_down(paddr+size-1,PAGE_SIZE);
	mapped_size=(size_t)(last-start)+PAGE_SIZE;
	if(dma_is_coherent(dev))prot|=IOMMU_CACHE;
	if((r=dma_iommu_map_batch(dev,start,mapped_size,prot,&batched))!=0||batched)return r;
	for(iova=start;;iova+=PAGE_SIZE){
		if((r=dma_iommu_map_page(dev,iova,iova,prot))!=0)goto rollback;
		if(iova==last)break;
		if(iova>UINT64_MAX-PAGE_SIZE){
			r=EOVERFLOW;
			goto rollback;
		}
	}
	return 0;
	rollback:
	mapped_end=iova;
	for(iova=start;iova<mapped_end;iova+=PAGE_SIZE)
		(void)dma_iommu_unmap_page(dev,iova);
	return r;
}

static void dma_iommu_unmap_range(device*dev,uint64_t iova,size_t size){
	uint64_t start,last;
	size_t mapped_size;
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev)||!size||iova>UINT64_MAX-(size-1))return;
	start=round_down(iova,PAGE_SIZE);
	last=round_down(iova+size-1,PAGE_SIZE);
	mapped_size=(size_t)(last-start)+PAGE_SIZE;
	if(dma_iommu_unmap_batch(dev,start,mapped_size))return;
	for(iova=start;;iova+=PAGE_SIZE){
		(void)dma_iommu_unmap_page(dev,iova);
		if(iova==last||iova>UINT64_MAX-PAGE_SIZE)break;
	}
}

static uint64_t dma_to_phys(device*dev,dma_addr_t dma){
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev))return dma;
	/* An attached domain owns the DMA address space.  Falling back to an
	 * identity address after a failed lookup could perform cache maintenance
	 * on an unrelated physical page. */
	return iommu_iova_to_phys_device(dev,dma);
}

/*
 * Probe runs with the device lock held, so this has to use the unlocked
 * accessor: taking dev->lock again here would deadlock the first driver
 * that allocates DMA memory from its own probe.
 */
bool dma_is_coherent(device*dev){
	fdt tree;
	int node,len;
	if(unlikely(!dev||(tree=device_get_fdt_locked(dev))==NULL))return false;
	node=dev->of.node;
	while(node>=0){
		if(fdt_getprop(tree,node,"dma-coherent",&len))return true;
		node=fdt_parent_offset(tree,node);
	}
	return false;
}

static void dma_for_device(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)||dma_coherent_cpu_range(dev,cpu,size)){
		mem_barrier();
		return;
	}
	switch(dir){
		case DMA_TO_DEVICE:cache_wb_data(cpu,size);break;
		case DMA_FROM_DEVICE:
		case DMA_BIDIRECTIONAL:cache_wb_inv_data(cpu,size);break;
	}
}

static void dma_for_cpu(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)||dma_coherent_cpu_range(dev,cpu,size)){
		mem_barrier();
		return;
	}
	if(dir==DMA_FROM_DEVICE||dir==DMA_BIDIRECTIONAL)
		cache_inv_data(cpu,size);
	else mem_barrier();
}

void*dma_alloc_coherent(device*dev,size_t size,dma_addr_t*dma){
	dma_coherent_mapping*m;
	memory_map_flags map_flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	void*cpu,*backing,*alias=NULL;
	size_t mapped_size;
	uint64_t mask;
	uintn_t phys;
	uintn_t flags;
	bool coherent;
	bool uncached;
	if(dma)*dma=UINT64_MAX;
	if(dev&&__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))return NULL;
	if(unlikely(!dma||size==0||size>SIZE_MAX-(PAGE_SIZE-1)))return NULL;
	mapped_size=round_up(size,PAGE_SIZE);
	mask=dma_coherent_mask(dev);
	if(mask<UINTN_MAX)backing=mm_mem_alloc_align_below(PAGE_SIZE,mapped_size,(uintn_t)mask);
	else backing=mm_mem_alloc_align(PAGE_SIZE,mapped_size);
	if(unlikely(!backing))return NULL;
	phys=mm_virt_to_phys((uintn_t)backing);
	if(unlikely(phys==UINTN_MAX||phys>mask||mapped_size-1U>mask-phys)){
		mm_mem_free(backing);
		return NULL;
	}
	/* Noncoherent devices must never observe a cached alias for a coherent
	 * allocation. Flush the allocator alias once, then expose only an uncached
	 * mapping of the same pages to the caller. Software fixtures that pass a
	 * NULL device, or a synthetic device with no DT node, have no bus master:
	 * keep the allocator's cached mapping so callers that rematerialize the
	 * CPU address with mm_phys_to_virt() see the same bytes the ring wrote. */
	coherent=dma_is_coherent(dev);
	uncached=!coherent&&dev&&device_get_fdt_locked(dev)&&
		(!dev->driver||dev->driver->type!=DRIVER_DISPLAY);
	if(uncached){
		alias=vmap_phys(phys,mapped_size,MEM_KERNEL,map_flags);
		if(!alias&&(uintn_t)backing!=phys){
			mm_mem_free(backing);
			return NULL;
		}
	}
	cpu=alias?:backing;
	/* An uncached alias can initialize the allocation without flushing every
	 * cache line of a large framebuffer.  Keep the cached fallback coherent. */
	memzero(cpu,mapped_size);
	if(uncached&&!alias)cache_wb_inv_data(backing,mapped_size);
	*dma=(dma_addr_t)phys;
	if(dma_iommu_map_range(dev,*dma,size)!=0){
		*dma=UINT64_MAX;
		if(alias)vfree(alias);
		mm_mem_free(backing);
		return NULL;
	}
	if(unlikely(!(m=zalloc(sizeof(*m))))){
		dma_iommu_unmap_range(dev,*dma,size);
		*dma=UINT64_MAX;
		if(alias)vfree(alias);
		mm_mem_free(backing);
		return NULL;
	}
	m->dev=dev,m->cpu=cpu,m->backing=backing,m->dma=*dma,m->size=mapped_size;
	m->cpu_coherent=coherent||(uncached&&alias);
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	m->next=dma_coherent_mappings,dma_coherent_mappings=m;
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	mem_barrier();
	return cpu;
}

void dma_free_coherent(device*dev,size_t size,void*cpu,dma_addr_t dma){
	dma_coherent_mapping**at,*m=NULL;
	uintn_t flags;
	(void)size;
	if(unlikely(!cpu))return;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(at=&dma_coherent_mappings;*at;at=&(*at)->next)
		if((*at)->dev==dev&&(*at)->cpu==cpu&&(*at)->dma==dma){
			m=*at,*at=m->next;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(m){
		/* The tracked span is authoritative.  A mismatched caller size must not
		 * leave a partial IOMMU mapping behind or unmap a neighbouring object. */
		dma_iommu_unmap_range(dev,m->dma,m->size);
		mem_barrier();
		if(m->cpu!=m->backing)vfree(m->cpu);
		mm_mem_free(m->backing);
		free(m);
		return;
	}
	WARN_ON(true);
}

dma_addr_t dma_map_single(device*dev,void*cpu,size_t size,dma_direction dir){
	uint64_t mask=dma_streaming_mask(dev);
	uintn_t phys;
	if(dev&&__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))return UINT64_MAX;
	if(unlikely(!cpu||size==0))return UINT64_MAX;
	phys=mm_virt_to_phys((uintn_t)cpu);
	if(unlikely(phys==UINTN_MAX||phys>mask||size-1U>mask-phys))return UINT64_MAX;
	dma_for_device(dev,cpu,size,dir);
	if(dma_iommu_map_range(dev,phys,size)!=0)return UINT64_MAX;
	return (dma_addr_t)phys;
}

void dma_unmap_single(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	dma_sync_single_for_cpu(dev,dma,size,dir);
	dma_iommu_unmap_range(dev,dma,size);
}

void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(dma_coherent_dma_range(dev,dma,size)){
		mem_barrier();
		return;
	}
	dma=dma_to_phys(dev,dma);
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_cpu(dev,(void*)cpu,size,dir);
}

void dma_sync_single_for_device(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(dma_coherent_dma_range(dev,dma,size)){
		mem_barrier();
		return;
	}
	dma=dma_to_phys(dev,dma);
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_device(dev,(void*)cpu,size,dir);
}

int dma_register_device(dma_device*engine){
	dma_device*it;
	unsigned i;
	if(unlikely(!engine||!engine->name||!engine->name[0]||!engine->ops||!engine->channels||!engine->channel_count))RET(EINVAL);
	spinlock_lock(&dma_devices_lock);
	for(it=dma_devices;it;it=it->next)if(it==engine||(it->name&&strcmp(it->name,engine->name)==0)){
		spinlock_unlock(&dma_devices_lock);RET(EEXIST);
	}
	spinlock_init(&engine->lock);
	engine->next_cookie=1;
	for(i=0;i<engine->channel_count;i++){
		engine->channels[i].device=engine;
		engine->channels[i].id=i;
		engine->channels[i].allocated=false;
		engine->channels[i].request=UINT32_MAX;
	}
	engine->next=dma_devices;
	dma_devices=engine;
	engine->registered=true;
	spinlock_unlock(&dma_devices_lock);
	return 0;
}
