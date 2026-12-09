/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#include "dma-private.h"
#include <kernel/mm/page.h>
#include <kernel/time/timer.h>
#include <kernel/core/cmdline.h>
#include <kernel/task/task.h>
#include <kernel/soc/dma-buffer.h>

static uint32_t dma_alloc_timing;
REGISTER_CMDLINE(dma_alloc_timing){
	.key="dma_alloc_timing=",.type=cmd_cb_unsigned,
	.target.uint32=&dma_alloc_timing,.val_len=sizeof(dma_alloc_timing),
	.max.uint32=1,
};

spinlock dma_devices_lock=spinlock_initiator;
dma_device*dma_devices;

typedef struct dma_iommu_page dma_iommu_page;
typedef struct dma_iommu_batch dma_iommu_batch;
typedef struct dma_coherent_mapping dma_coherent_mapping;
typedef struct dma_coherent_alias dma_coherent_alias;
struct dma_iommu_page{
	device*dev;
	const iommu_domain*domain;
	uint64_t iova;
	uint64_t paddr;
	unsigned prot;
	unsigned refs;
	/* Provider callbacks run outside dma_iommu_lock.  A transitional entry
	 * reserves this IOVA so another mapper cannot install it concurrently. */
	bool changing;
	bool reserved;
	dma_iommu_batch*batch;
	dma_iommu_page*next;
	dma_iommu_page**previous;
	dma_iommu_page*hash_next;
};

struct dma_iommu_batch{
	bool unmapping;
	/* A streaming buffer remapped into the aperture: its IOVA is private to the domain. */
	bool streaming;
	size_t live;
	uint64_t iova;
	size_t size;
	dma_iommu_page pages[];
};

struct dma_coherent_alias {
	dma_coherent_alias *next;
	dma_addr_t dma;
	size_t size, unmapped;
	dma_direction direction;
	bool busy;
};

struct dma_coherent_mapping{
	device*dev;
	const iommu_domain*domain;
	void*cpu;
	void*backing;
	page**pages;
	page**physical_pages;
	size_t page_count,mapped;
	dma_iommu_batch*batch;
	dma_addr_t dma;
	size_t size;
	bool uncached;
	/* Hardware-coherent RAM and uncached CPU aliases need only ordering. */
	bool cpu_coherent;
	bool translated;
	bool failed_alloc;
	bool closing;
	bool busy;
	unsigned int map_inflight;
	/* dma_buffer_acquire() views: CPU page pins, not IOMMU map changes. */
	unsigned int views;
	size_t unmapped;
	dma_coherent_alias *aliases;
	dma_coherent_mapping*next;
};

static spinlock dma_iommu_lock=spinlock_initiator;
static dma_iommu_page*dma_iommu_pages;
static dma_iommu_page*dma_iommu_hash[1024];
static spinlock dma_coherent_lock=spinlock_initiator;
static dma_coherent_mapping*dma_coherent_mappings;

int dma_iommu_visit_iova(const iommu_domain*domain,device*consumer,
	dma_iova_visitor visit,void*context,uint64_t*pages){
	uintn_t flags=spinlock_lock_irqsave(&dma_iommu_lock);
	int r=0;
	*pages=0;
	for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next){
		if(p->domain!=domain)continue;
		if(p->dev==consumer)(*pages)++;
		if(visit&&(r=visit(context,p->iova,p->iova+PAGE_SIZE-1U)))break;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return r;
}

static bool range_contains(uint64_t base,size_t span,uint64_t at,size_t size);
static int dma_coherent_retire(dma_coherent_mapping *mapping);
static int dma_noncontiguous_unmap(dma_coherent_mapping *mapping);
static int dma_noncontiguous_shutdown(device *dev);
static void *dma_alloc_noncontiguous_aligned(device *dev, size_t size, dma_addr_t *dma,
					   unsigned attrs, size_t alignment);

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

#define DMA_HANDOFF_REPORT_LIMIT 8U

static size_t dma_handoff_note_owner(device**owners,size_t count,device*owner){
	for(size_t i=0;i<count;i++)if(owners[i]==owner)return count;
	if(count<DMA_HANDOFF_REPORT_LIMIT)owners[count++]=owner;
	return count;
}

/* Every uncovered owner is named, so one failed handoff shows all that is missing. */
int dma_handoff_check_coverage(bool(*covered)(device*dev,void*context),void*context){
	device*coherent[DMA_HANDOFF_REPORT_LIMIT],*translated[DMA_HANDOFF_REPORT_LIMIT];
	size_t coherent_count=0,translated_count=0;
	if(!covered)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(dma_coherent_mapping*m=dma_coherent_mappings;m;m=m->next)
		if(m->dev&&!covered(m->dev,context))
			coherent_count=dma_handoff_note_owner(coherent,coherent_count,m->dev);
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next)
		if(p->dev&&!covered(p->dev,context))
			translated_count=dma_handoff_note_owner(translated,translated_count,p->dev);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	for(size_t i=0;i<coherent_count;i++)
		log_warn("DMA owner %s has no handoff participant", coherent[i]->id);
	for(size_t i=0;i<translated_count;i++)
		log_warn("IOMMU DMA owner %s has no handoff participant", translated[i]->id);
	return coherent_count||translated_count?ENOTSUP:0;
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

static bool dma_ranges_overlap(uint64_t first, size_t first_size,
			       uint64_t second, size_t second_size)
{
	if (!first_size || !second_size)
		return false;
	return first <= second ? second - first < first_size : first - second < second_size;
}

int dma_iommu_reserve_range(iommu_domain*domain,uint64_t start,size_t size,
	int(*commit)(void*),void*context){
	uintn_t flags=spinlock_lock_irqsave(&dma_iommu_lock);
	int r=0;
	for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next)
		if(p->domain==domain&&dma_ranges_overlap(start,size,p->iova,PAGE_SIZE)){
			r=EBUSY;
			break;
		}
	if(!r)r=commit(context);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return r;
}

static bool dma_backing_overlap(dma_coherent_mapping *mapping, void *cpu,
				uint64_t physical, bool physical_valid, size_t size)
{
	if (!mapping->pages)
		return dma_ranges_overlap((uintptr_t)cpu, size, (uintptr_t)mapping->backing,
					  mapping->size) ||
		       (physical_valid && dma_ranges_overlap(physical, size, mapping->dma,
							    mapping->size));
	/* Keep ownership checks bounded while holding the global DMA lock. */
	for (unsigned int kind = 0; kind < (physical_valid ? 2U : 1U); kind++) {
		uint64_t address = kind ? physical : (uintptr_t)cpu;
		size_t low = 0, high = mapping->page_count;
		uint64_t first = kind ? page_to_phys(mapping->physical_pages[0]) :
			(uintptr_t)page_to_virt(mapping->physical_pages[0]);
		uint64_t last = kind ? page_to_phys(mapping->physical_pages[high - 1]) :
			(uintptr_t)page_to_virt(mapping->physical_pages[high - 1]);

		if (!dma_ranges_overlap(address, size, first, last - first + PAGE_SIZE))
			continue;
		while (low < high) {
			size_t mid = low + (high - low) / 2;
			uint64_t base = kind ? page_to_phys(mapping->physical_pages[mid]) :
				(uintptr_t)page_to_virt(mapping->physical_pages[mid]);

			if (address >= base && address - base >= PAGE_SIZE)
				low = mid + 1;
			else
				high = mid;
		}
		if (low < mapping->page_count) {
			uint64_t base = kind ? page_to_phys(mapping->physical_pages[low]) :
				(uintptr_t)page_to_virt(mapping->physical_pages[low]);

			if (dma_ranges_overlap(address, size, base, PAGE_SIZE))
				return true;
		}
	}
	return false;
}

static int dma_coherent_map_begin(device *dev, void *cpu, uint64_t physical,
				  bool physical_valid, size_t size, dma_coherent_mapping **pin)
{
	dma_coherent_mapping *mapping, *found = NULL;
	uintn_t flags;
	int r = 0;

	*pin = NULL;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (mapping = dma_coherent_mappings; mapping; mapping = mapping->next) {
		if (!dma_ranges_overlap((uintptr_t)cpu, size, (uintptr_t)mapping->cpu,
					mapping->size) &&
		    !dma_backing_overlap(mapping, cpu, physical, physical_valid, size))
			continue;
		/* Cross-device sharing needs separate allocation lifetime tracking. */
		if (mapping->closing || mapping->busy || mapping->dev != dev ||
		    (found && found != mapping)) {
			r = EBUSY;
			break;
		}
		if (mapping->pages &&
		    !range_contains((uintptr_t)mapping->cpu, mapping->size, (uintptr_t)cpu, size)) {
			r = EINVAL;
			break;
		}
		if (!mapping->pages &&
		    ((physical_valid && !range_contains(mapping->dma, mapping->size,
						       physical, size)) ||
		    (!physical_valid &&
		     !range_contains((uintptr_t)mapping->cpu, mapping->size,
				     (uintptr_t)cpu, size) &&
		     !range_contains((uintptr_t)mapping->backing, mapping->size,
				     (uintptr_t)cpu, size)))) {
			r = EINVAL;
			break;
		}
		found = mapping;
	}
	if (!r && found) {
		if (found->map_inflight == UINT_MAX)
			r = EOVERFLOW;
		else {
			found->map_inflight++;
			*pin = found;
		}
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return r;
}

static void dma_coherent_map_end(dma_coherent_mapping *pin)
{
	uintn_t flags;

	if (!pin)
		return;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	assert(pin->map_inflight);
	pin->map_inflight--;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
}

static void dma_buffer_view_end(dma_coherent_mapping *owner)
{
	uintn_t flags;

	if (!owner)
		return;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	assert(owner->views);
	owner->views--;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
}

int dma_buffer_acquire(device*dev,void*cpu,dma_addr_t dma,size_t size,dma_buffer_view**out){
	dma_coherent_mapping*mapping;
	dma_buffer_view*view;
	uintn_t flags;
	int r=ENOENT;
	if(!dev||!cpu||!size||!out)return EINVAL;
	*out=NULL;
	if(size>SIZE_MAX-(PAGE_SIZE-1))return EOVERFLOW;
	if(!(view=zalloc(sizeof(*view))))return ENOMEM;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(mapping=dma_coherent_mappings;mapping;mapping=mapping->next)
		if(mapping->dev==dev&&mapping->cpu==cpu&&mapping->dma==dma&&size<=mapping->size){
			r=EBUSY;
			if(mapping->closing||mapping->busy)break;
			if(mapping->views==UINT_MAX){r=EOVERFLOW;break;}
			mapping->views++;
			view->owner=mapping;
			view->cpu=cpu,view->size=size,view->refs=1;
			view->uncached=mapping->uncached;
			r=0;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(r){free(view);return r;}
	view->npages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	if(!(view->pages=calloc(view->npages,sizeof(*view->pages)))){dma_buffer_put(view);return ENOMEM;}
	for(size_t i=0;i<view->npages;i++){
		view->pages[i]=mapping->pages?mapping->pages[i]:
			phys_to_page(mm_virt_to_phys((uintn_t)mapping->backing+i*PAGE_SIZE));
		if(!view->pages[i]){dma_buffer_put(view);return EFAULT;}
	}
	*out=view;
	return 0;
}

void dma_buffer_get(dma_buffer_view*view){
	if(view)__atomic_add_fetch(&view->refs,1U,__ATOMIC_RELAXED);
}

void dma_buffer_put(dma_buffer_view*view){
	if(!view||__atomic_sub_fetch(&view->refs,1U,__ATOMIC_ACQ_REL))return;
	dma_buffer_view_end(view->owner);
	free(view->pages);
	free(view);
}

static uint64_t dma_streaming_mask(device*dev){
	return dev&&dev->dma_mask?dev->dma_mask:UINT64_MAX;
}

static uint64_t dma_coherent_mask(device*dev){
	return dev&&dev->coherent_dma_mask?dev->coherent_dma_mask:UINT64_MAX;
}

size_t dma_max_coherent_size(device *dev)
{
	uint64_t mask = dma_coherent_mask(dev);
	size_t size = (size_t)PAGE_SIZE << (MAX_ORDER - 1);

	if (mask < PAGE_SIZE - 1)
		return 0;
	while (size - 1 > mask)
		size >>= 1;
	return size;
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

static bool dma_coherent_cpu_range(device *dev, const void *cpu, size_t size)
{
	dma_coherent_mapping *m;
	uintn_t flags;
	bool found = false;

	if (!cpu || !size)
		return false;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (m = dma_coherent_mappings; m; m = m->next) {
		if (!m->cpu_coherent || m->dev != dev ||
		    !range_contains((uintn_t)m->cpu, m->size, (uintn_t)cpu, size))
			continue;
		found = true;
		break;
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return found;
}

bool dma_coherent_is_cpu_coherent(device*dev,const void*cpu){
	return dma_coherent_cpu_range(dev,cpu,1);
}

int dma_sync_coherent(device*dev,const void*cpu,dma_addr_t dma,size_t size){
	dma_coherent_mapping*mapping;
	uintn_t flags;
	bool owned=false;
	if(!dev||!cpu||!size)return EINVAL;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(mapping=dma_coherent_mappings;mapping;mapping=mapping->next)
		if(mapping->dev==dev&&mapping->cpu_coherent&&
			range_contains((uintn_t)mapping->cpu,mapping->size,(uintn_t)cpu,size)&&
			range_contains(mapping->dma,mapping->size,dma,size)){
			owned=true;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(!owned)return EXDEV;
	mem_barrier();
	return 0;
}

static bool dma_coherent_dma_range(device *dev, dma_addr_t dma, size_t size)
{
	dma_coherent_mapping *m;
	uintn_t flags;
	bool found = false;

	if (!size)
		return false;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (m = dma_coherent_mappings; m; m = m->next) {
		if (!m->cpu_coherent || m->dev != dev ||
		    !range_contains(m->dma, m->size, dma, size))
			continue;
		found = true;
		break;
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return found;
}

static dma_iommu_page**dma_iommu_bucket(uint64_t iova){
	return &dma_iommu_hash[(iova/PAGE_SIZE)%ARRAY_SIZE(dma_iommu_hash)];
}

static dma_iommu_page**dma_iommu_find_locked(device*dev,uint64_t iova){
	dma_iommu_page**at;
	for(at=dma_iommu_bucket(iova);*at;at=&(*at)->hash_next)
		if((*at)->dev==dev&&(*at)->iova==iova)break;
	return at;
}

static void dma_iommu_link_locked(dma_iommu_page*page){
	dma_iommu_page**bucket=dma_iommu_bucket(page->iova);

	page->next=dma_iommu_pages;
	page->previous=&dma_iommu_pages;
	if(page->next)page->next->previous=&page->next;
	dma_iommu_pages=page;
	page->hash_next=*bucket;
	*bucket=page;
}

static void dma_iommu_unlink_locked(dma_iommu_page*page){
	dma_iommu_page**at=dma_iommu_find_locked(page->dev,page->iova);

	assert(*at==page);
	*at=page->hash_next;
	*page->previous=page->next;
	if(page->next)page->next->previous=page->previous;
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

static int dma_iommu_check_identity(const iommu_domain*domain,uint64_t start,size_t size){
	uint64_t next;
	int r=iommu_reserved_iova_next(domain,start,size,&next);
	/* A reservation reaching the end of the address space still just blocks this alias. */
	if(r==ENOSPC||(!r&&next!=start))return EBUSY;
	return r;
}

static int dma_iommu_map_page(
	device*dev,uint64_t iova,uint64_t paddr,unsigned prot
){
	dma_iommu_page**at,*page,*allocated=NULL;
	const iommu_domain*domain=iommu_device_domain(dev);
	uintn_t flags;
	int r;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		if((r=dma_iommu_check_identity(domain,iova,PAGE_SIZE))){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			free(allocated);
			return r;
		}
		for(page=*dma_iommu_bucket(iova);page;page=page->hash_next)
			if(page->reserved&&page->domain==domain&&page->iova==iova)break;
		if(page){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			free(allocated);
			return EBUSY;
		}
		at=dma_iommu_find_locked(dev,iova);
		if((page=*at)){
			if(page->reserved){
				spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
				free(allocated);
				return EBUSY;
			}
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
		page->dev=dev,page->domain=domain,page->iova=iova,page->paddr=paddr;
		page->prot=prot,page->refs=1,page->changing=true;
		dma_iommu_link_locked(page);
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
		if(r)dma_iommu_unlink_locked(page);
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
		if(page->reserved){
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
		if(unmapped)dma_iommu_unlink_locked(page);
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(unmapped)dma_iommu_page_free(page);
	return unmapped;
}

/* Every IOMMU unmap ends with a full TLB flush, too costly to pay for each page
 * of a framebuffer: the device's pages go a contiguous IOVA run at a time. */
int dma_shutdown_unmap(device*dev){
	int r;
	if(!dev||!__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))return EPERM;
	if((r=dma_noncontiguous_shutdown(dev)))return r;
	for(;;){
		dma_iommu_page*first=NULL,*last=NULL;
		size_t count=0;
		uintn_t flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(dma_iommu_page*p=dma_iommu_pages;p;p=p->next)if(p->dev==dev){
			first=p;
			break;
		}
		if(!first){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return 0;
		}
		if(first->changing){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return EBUSY;
		}
		/* A mapping links its pages next to each other, in either IOVA order. */
		uint64_t low=first->iova,high=first->iova;
		for(dma_iommu_page*p=first;p&&p->dev==dev&&!p->changing;p=p->next){
			if(p!=first&&p->iova!=low-PAGE_SIZE&&p->iova!=high+PAGE_SIZE)break;
			low=MIN(low,p->iova);
			high=MAX(high,p->iova);
			p->changing=true;
			last=p;
			count++;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		size_t size=count*PAGE_SIZE;
		bool removed=iommu_unmap_device(dev,low,size)==size;
		/* Claimed pages stay adjacent: new links only ever go to the head. */
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(dma_iommu_page*p=first,*next;;p=next){
			next=p->next;
			if(removed)dma_iommu_unlink_locked(p);
			else p->changing=false;
			if(p==last)break;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(!removed)return EIO;
		for(dma_iommu_page*p=first,*next;;p=next){
			bool end=p==last;
			next=p->next;
			dma_iommu_page_free(p);
			if(end)break;
		}
	}
}

static bool dma_iommu_range_available_locked(
	device*dev,const iommu_domain*domain,uint64_t start,size_t count
){
	for(size_t index=0;index<count;index++){
		uint64_t iova=start+index*PAGE_SIZE;

		for(dma_iommu_page*p=*dma_iommu_bucket(iova);p;p=p->hash_next)
			if(p->iova==iova&&(p->dev==dev||(p->reserved&&p->domain==domain)))
				return false;
	}
	return true;
}

static void dma_iommu_batch_link_locked(
	dma_iommu_batch*batch,device*dev,const iommu_domain*domain,
	uint64_t start,unsigned prot,size_t count
){
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=&batch->pages[index];
		page->dev=dev;
		page->domain=domain;
		page->iova=start+(uint64_t)index*PAGE_SIZE;
		page->paddr=page->iova;
		page->prot=prot;
		page->refs=1;
		page->changing=true;
		page->batch=batch;
		dma_iommu_link_locked(page);
	}
}

static int dma_iommu_map_batch(device*dev,uint64_t start,size_t size,unsigned prot,bool*used){
	dma_iommu_batch*batch;
	const iommu_domain*domain=iommu_device_domain(dev);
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
	batch->iova=start;
	batch->size=size;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	if((r=dma_iommu_check_identity(domain,start,size))){
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		free(batch);
		*used=true;
		return r;
	}
	if(!dma_iommu_range_available_locked(dev,domain,start,count)){
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		free(batch);
		return 0;
	}
	dma_iommu_batch_link_locked(batch,dev,domain,start,prot,count);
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
		if(r)dma_iommu_unlink_locked(page);
		else page->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(r&&intact)free(batch);
	return r;
}

static bool dma_iommu_unmap_batch(device*dev,uint64_t start,size_t size){
	dma_iommu_batch*batch=NULL;
	size_t count=size/PAGE_SIZE;
	size_t done=0,first=count,unmapped;
	uintn_t flags;
	bool eligible=true,resumed=false;
	if(!size||size%PAGE_SIZE)return false;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=*dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		if(!page){
			if(first<count)eligible=false;
			if(!eligible)break;
			continue;
		}
		if(first==count){
			first=index;
			batch=page->batch;
			resumed=page->changing;
			if(!batch||batch->iova!=start||batch->size!=size)eligible=false;
			else if(batch->unmapping){
				spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
				return true;
			}
		}
		if(!batch||page->batch!=batch||page->reserved||page->refs!=1U||
			page->changing!=resumed){
			eligible=false;
			break;
		}
	}
	if(eligible&&(!batch||__atomic_load_n(&batch->live,__ATOMIC_ACQUIRE)!=
		count-first))eligible=false;
	if(eligible&&!resumed)for(size_t index=first;index<count;index++){
		dma_iommu_page*page=*dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		page->changing=true;
	}
	if(eligible)batch->unmapping=true;
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(!eligible)return false;
	done=first*PAGE_SIZE;
	while(done<size){
		first=done/PAGE_SIZE;
		size_t last;

		unmapped=iommu_unmap_device(dev,start+(uint64_t)done,size-done);
		if(!unmapped||unmapped>size-done||unmapped%PAGE_SIZE)break;
		last=(done+unmapped)/PAGE_SIZE;
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(size_t index=first;index<last;index++){
			dma_iommu_page**at=dma_iommu_find_locked(
				dev,start+(uint64_t)index*PAGE_SIZE
			);
			dma_iommu_page*page=*at;
			if(WARN_ON(!page||page->batch!=batch))continue;
			dma_iommu_unlink_locked(page);
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(done+unmapped<size)
			for(size_t index=first;index<last;index++)
				dma_iommu_page_free(&batch->pages[index]);
		done+=unmapped;
	}
	if(done==size){
		free(batch);
	}else{
		/* Retain incomplete ranges so a repeat request resumes this batch. */
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		batch->unmapping=false;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	}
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

/* An identity alias the domain cannot hold: the pages lie outside its aperture. */
static bool dma_iommu_outside_aperture(device*dev,uint64_t paddr,size_t size){
	const iommu_domain*domain;
	uint64_t start,end;
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev))return false;
	domain=iommu_device_domain(dev);
	if(!domain||!size||paddr>UINT64_MAX-(size-1))return false;
	start=round_down(paddr,PAGE_SIZE);
	end=round_down(paddr+size-1,PAGE_SIZE);
	if(end>UINT64_MAX-(PAGE_SIZE-1))return true;
	end+=PAGE_SIZE-1;
	return start<domain->aperture_start||end>domain->aperture_end;
}

/* No page of the domain, from any device, may already use these IOVAs. */
static bool dma_iommu_domain_free_locked(const iommu_domain*domain,uint64_t start,size_t count){
	for(size_t index=0;index<count;index++){
		uint64_t iova=start+(uint64_t)index*PAGE_SIZE;
		for(dma_iommu_page*p=*dma_iommu_bucket(iova);p;p=p->hash_next)
			if(p->domain==domain&&p->iova==iova)return false;
	}
	return true;
}

/* Tries of one translated map before a range that keeps being taken fails it. */
#define DMA_IOMMU_MAP_TRIES 16U

#ifdef CONFIG_FULL_SELFTEST
/* Selftests take or refuse the range here, between the claim and the map. */
static int(*dma_iommu_map_test_hook)(device*dev,uint64_t iova,size_t size);

void dma_iommu_test_set_map_hook(int(*hook)(device*dev,uint64_t iova,size_t size)){
	__atomic_store_n(&dma_iommu_map_test_hook,hook,__ATOMIC_RELEASE);
}
#endif

/* The search goes on past [iova, iova+size); false when nothing lies past it. */
static bool dma_iommu_search_past(uint64_t iova,size_t size,uint64_t*minimum){
	if(iova>UINT64_MAX-size)return false;
	*minimum=iova+size;
	return true;
}

/*
 * Maps a streaming buffer at an IOVA inside the aperture. The IOVA is
 * claimed under dma_iommu_lock like noncontiguous allocations before the
 * page tables change, and unmaps as one batch.
 */
static int dma_iommu_map_translated(device*dev,uint64_t paddr,size_t size,dma_addr_t*dma){
	static bool warned;
	const iommu_domain*domain=iommu_device_domain(dev);
	uint64_t start=round_down(paddr,PAGE_SIZE);
	uint64_t last=round_down(paddr+size-1,PAGE_SIZE);
	size_t mapped_size=(size_t)(last-start)+PAGE_SIZE;
	size_t count=mapped_size/PAGE_SIZE;
	unsigned prot=IOMMU_READ|IOMMU_WRITE|IOMMU_NOEXEC;
	uint64_t minimum=PAGE_SIZE,iova=0;
	dma_iommu_batch*batch;
	uintn_t flags;
	bool claimed=false;
	unsigned tries=0;
	int r;
	if(!domain)return ENOTSUP;
	if(dma_is_coherent(dev))prot|=IOMMU_CACHE;
	if(count>(SIZE_MAX-sizeof(*batch))/sizeof(batch->pages[0]))return EOVERFLOW;
	batch=zalloc(sizeof(*batch)+count*sizeof(batch->pages[0]));
	if(!batch)return ENOMEM;
	batch->live=count;
	batch->streaming=true;
search:
	if(++tries>DMA_IOMMU_MAP_TRIES){
		r=EBUSY;
		goto failed;
	}
	while(!claimed){
		r=iommu_find_iova_device(dev,minimum,dma_streaming_mask(dev),mapped_size,&iova);
		if(r)break;
		/*
		 * A hole the consumer reserves after the search is not refused by the
		 * map, so reservations are checked again with the DMA layer's pages.
		 */
		uint64_t next=iova;
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		r=iommu_reserved_iova_next(domain,iova,mapped_size,&next);
		if(r){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			break;
		}
		if(next==iova&&dma_iommu_domain_free_locked(domain,iova,count)){
			batch->iova=iova;
			batch->size=mapped_size;
			for(size_t index=0;index<count;index++){
				dma_iommu_page*page=&batch->pages[index];
				page->dev=dev;
				page->domain=domain;
				page->iova=iova+(uint64_t)index*PAGE_SIZE;
				page->paddr=start+(uint64_t)index*PAGE_SIZE;
				page->prot=prot;
				page->refs=1;
				page->changing=true;
				page->batch=batch;
				dma_iommu_link_locked(page);
			}
			claimed=true;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		/* A reservation or another DMA mapping holds it: search past what holds it. */
		if(!claimed&&next>iova)minimum=next;
		else if(!claimed&&!dma_iommu_search_past(iova,mapped_size,&minimum)){
			r=ENOSPC;
			break;
		}
	}
	if(claimed){
		r=0;
#ifdef CONFIG_FULL_SELFTEST
		int(*hook)(device*,uint64_t,size_t)=__atomic_load_n(&dma_iommu_map_test_hook,__ATOMIC_ACQUIRE);
		if(hook)r=hook(dev,iova,mapped_size);
#endif
		if(!r)r=iommu_map_device(dev,iova,start,mapped_size,prot);
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(size_t index=0;index<count;index++){
			dma_iommu_page*page=&batch->pages[index];
			if(r)dma_iommu_unlink_locked(page);
			else page->changing=false;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		/*
		 * Only a range taken outside the DMA layer since the search is retried:
		 * a new search proves it by finding another place. A refusal the range
		 * still looks free for, such as a detaching attachment, fails here.
		 */
		if(r==EBUSY||r==EEXIST){
			uint64_t again=iova;
			if(!iommu_find_iova_device(dev,iova,dma_streaming_mask(dev),mapped_size,&again)&&
				again!=iova){
				claimed=false;
				minimum=again;
				goto search;
			}
		}
	}
failed:
	if(r){
		free(batch);
		if(!__atomic_exchange_n(&warned,true,__ATOMIC_RELAXED))
			log_warn("translated DMA map for %s failed: %s",dev->id,strerror(r));
		return r;
	}
	*dma=iova+(paddr-start);
	return 0;
}

static int dma_coherent_unmap_checked(dma_coherent_mapping *mapping)
{
	dma_iommu_page *page;
	uint64_t address;
	size_t offset;
	uintn_t flags;
	int r = 0;
	if (mapping->pages)
		return dma_noncontiguous_unmap(mapping);

	if (mapping->translated != (iommu_device_is_attached(mapping->dev) &&
				     !iommu_device_dma_direct(mapping->dev)))
		return EBUSY;
	if (!mapping->translated)
		return 0;
	flags = spinlock_lock_irqsave(&dma_iommu_lock);
	for (offset = mapping->unmapped; offset < mapping->size; offset += PAGE_SIZE) {
		address = mapping->dma + offset;
		page = *dma_iommu_find_locked(mapping->dev, address);
		if (!page && mapping->failed_alloc)
			continue;
		if (!page || !page->refs) {
			r = EIO;
			break;
		}
		if (page->changing || page->refs != 1) {
			r = EBUSY;
			break;
		}
	}
	if (!r)
		for (offset = mapping->unmapped; offset < mapping->size; offset += PAGE_SIZE) {
			page = *dma_iommu_find_locked(mapping->dev, mapping->dma + offset);
			if (page)
				page->changing = true;
		}
	spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
	if (r)
		return r;
	while (mapping->unmapped < mapping->size) {
		dma_iommu_page *retired = NULL;
		size_t run = 0, done;

		address = mapping->dma + mapping->unmapped;
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		page = *dma_iommu_find_locked(mapping->dev, address);
		if (page)
			while (run < mapping->size - mapping->unmapped &&
			       *dma_iommu_find_locked(mapping->dev, address + run))
				run += PAGE_SIZE;
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (!page && mapping->failed_alloc) {
			done = PAGE_SIZE;
		} else {
			done = iommu_unmap_device(mapping->dev, address, run);
			if (!done || done > run || done % PAGE_SIZE) {
				r = EIO;
				break;
			}
			flags = spinlock_lock_irqsave(&dma_iommu_lock);
			for (offset = 0; offset < done; offset += PAGE_SIZE) {
				page = *dma_iommu_find_locked(mapping->dev, address + offset);
				assert(page && page->changing && page->refs == 1);
				dma_iommu_unlink_locked(page);
				page->next = retired;
				retired = page;
			}
			spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
			while (retired) {
				page = retired;
				retired = retired->next;
				dma_iommu_page_free(page);
			}
		}
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		mapping->unmapped += done;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	}
	if (r) {
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		for (offset = mapping->unmapped; offset < mapping->size; offset += PAGE_SIZE) {
			page = *dma_iommu_find_locked(mapping->dev, mapping->dma + offset);
			if (page)
				page->changing = false;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
	}
	return r;
}

static int dma_coherent_alias_unmap(device *dev, dma_addr_t dma, size_t size,
				    dma_direction direction, bool *owned)
{
	dma_coherent_mapping *mapping;
	dma_coherent_alias *alias = NULL, **at;
	dma_iommu_page *page;
	uint64_t start;
	size_t span;
	uintn_t flags;
	bool streaming;
	int r = 0;

	*owned = false;
	flags = spinlock_lock_irqsave(&dma_iommu_lock);
	page = *dma_iommu_find_locked(dev, round_down(dma, PAGE_SIZE));
	streaming = page && page->batch && page->batch->streaming;
	spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (mapping = dma_coherent_mappings; mapping; mapping = mapping->next) {
		/* A remapped streaming IOVA can equal another domain's handle. */
		if (streaming) {
			if (mapping->dev != dev)
				continue;
		} else {
			if (!dma_ranges_overlap(dma, size, mapping->dma, mapping->size))
				continue;
			*owned = true;
		}
		if (mapping->dev != dev)
			continue;
		for (alias = mapping->aliases; alias; alias = alias->next)
			if (alias->dma == dma && alias->size == size &&
			    alias->direction == direction && !alias->busy)
				break;
		if (alias)
			break;
	}
	if (!alias) {
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return *owned ? EINVAL : 0;
	}
	/* Its pages are a batch of their own: drop the pin, the caller unmaps. */
	if (streaming) {
		for (at = &mapping->aliases; *at != alias; at = &(*at)->next)
			;
		*at = alias->next;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		free(alias);
		return 0;
	}
	alias->busy = true;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	dma_sync_single_for_cpu(dev, dma, size, direction);
	if (mapping->translated != (iommu_device_is_attached(dev) &&
				     !iommu_device_dma_direct(dev))) {
		r = EBUSY;
		goto done;
	}
	if (!mapping->translated)
		goto done;
	if (mapping->pages)
		goto done;
	start = round_down(dma, PAGE_SIZE);
	span = (size_t)(round_down(dma + size - 1, PAGE_SIZE) - start) + PAGE_SIZE;
	while (alias->unmapped < span) {
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		page = *dma_iommu_find_locked(dev, start + alias->unmapped);
		if (!page || page->refs < 2)
			r = EIO;
		else if (page->changing)
			r = EBUSY;
		else
			page->refs--;
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (r)
			break;
		alias->unmapped += PAGE_SIZE;
	}
done:
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	if (r) {
		alias->busy = false;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return r;
	}
	for (at = &mapping->aliases; *at && *at != alias; at = &(*at)->next)
		;
	assert(*at == alias);
	*at = alias->next;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	free(alias);
	return 0;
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

#ifdef CONFIG_FULL_SELFTEST
/* Fail the contiguous attempt, as RAM a kexec hands over can. */
bool dma_test_no_contiguous;
#endif

void *dma_alloc_coherent(device *dev, size_t size, dma_addr_t *dma)
{
	dma_coherent_mapping *mapping;
	const iommu_domain *domain;
	memory_map_flags map_flags = {.num = MEM_FLAG_RW | MEM_FLAG_UNCACHED};
	void *backing, *alias = NULL, *cpu;
	size_t mapped_size, alignment = PAGE_SIZE;
	uint64_t mask, next;
	uintn_t physical, flags;
	bool coherent, uncached, translated;
	int r;

	if (dma)
		*dma = UINT64_MAX;
	if ((dev && __atomic_load_n(&dev->dma_stopped, __ATOMIC_ACQUIRE)) ||
	    !dma || !size || size > SIZE_MAX - (PAGE_SIZE - 1))
		return NULL;
	mapping = zalloc(sizeof(*mapping));
	if (!mapping)
		return NULL;
	mapped_size = round_up(size, PAGE_SIZE);
	while (alignment < mapped_size) {
		if (alignment > SIZE_MAX / 2)
			goto fail_mapping;
		alignment *= 2;
	}
	mask = dma_coherent_mask(dev);
	domain = iommu_device_domain(dev);
	translated = domain && !domain->dma_direct;
	backing = !translated && mask < UINTN_MAX ? mm_mem_alloc_align_below(alignment, mapped_size,
							   (uintn_t)mask) :
		mm_mem_alloc_align(alignment, mapped_size);
#ifdef CONFIG_FULL_SELFTEST
	if (backing && dma_test_no_contiguous) {
		mm_mem_free(backing);
		backing = NULL;
	}
#endif
	/*
	 * RAM handed over by a kexec may hold no free run this large; a
	 * translated device takes scattered pages, as Linux iommu-dma does.
	 */
	if (!backing && translated) {
		free(mapping);
		return dma_alloc_noncontiguous_aligned(dev, size, dma, 0, alignment);
	}
	if (!backing)
		goto fail_mapping;
	physical = mm_virt_to_phys((uintn_t)backing);
	if (physical == UINTN_MAX)
		goto fail_backing;
	if (translated &&
	    (physical > mask || mapped_size - 1U > mask - physical ||
	     physical < domain->aperture_start || physical > domain->aperture_end ||
	     mapped_size - 1U > domain->aperture_end - physical))
		goto alloc_iova;
	if (translated) {
		r = iommu_reserved_iova_next(domain, physical, mapped_size, &next);
		if (r == ENOSPC || (!r && next != physical))
			goto alloc_iova;
		if (r)
			goto fail_backing;
	}
	if (physical > mask || mapped_size - 1U > mask - physical)
		goto fail_backing;
	coherent = dma_is_coherent(dev);
	uncached = !coherent && dev && device_get_fdt_locked(dev) &&
		(!dev->driver || dev->driver->type != DRIVER_DISPLAY);
	if (uncached) {
		/* Discard cache lines left by the previous cached owner. */
		cache_wb_inv_data(backing, mapped_size);
		alias = vmap_phys(physical, mapped_size, MEM_KERNEL, map_flags);
		if (!alias)
			goto fail_backing;
	}
	cpu = alias ? alias : backing;
	memzero(cpu, mapped_size);
	mapping->dev = dev;
	mapping->cpu = cpu;
	mapping->backing = backing;
	mapping->dma = physical;
	mapping->size = mapped_size;
	mapping->uncached = uncached && alias;
	mapping->cpu_coherent = coherent || mapping->uncached;
	mapping->translated = iommu_device_is_attached(dev) && !iommu_device_dma_direct(dev);
	mapping->busy = true;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->next = dma_coherent_mappings;
	dma_coherent_mappings = mapping;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	r = dma_iommu_map_range(dev, physical, size);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	if (mapping->closing && !r)
		r = EBUSY;
	mapping->failed_alloc = r != 0;
	mapping->closing |= r != 0;
	if (!r)
		mapping->busy = false;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	if (r) {
		(void)dma_coherent_retire(mapping);
		return NULL;
	}
	*dma = physical;
	mem_barrier();
	return cpu;

alloc_iova:
	mm_mem_free(backing);
	free(mapping);
	return dma_alloc_noncontiguous_aligned(dev, size, dma, 0, alignment);

fail_backing:
	mm_mem_free(backing);
fail_mapping:
	free(mapping);
	return NULL;
}

static void dma_noncontiguous_unreserve(dma_coherent_mapping *mapping)
{
	dma_iommu_batch *batch = mapping->batch;
	dma_iommu_page **at;
	uintn_t flags;

	if (!batch)
		return;
	flags = spinlock_lock_irqsave(&dma_iommu_lock);
	for (at = &dma_iommu_pages; *at;) {
		if ((*at)->batch == batch)
			dma_iommu_unlink_locked(*at);
		else
			at = &(*at)->next;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->batch = NULL;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	free(batch);
}

static int dma_noncontiguous_next(dma_coherent_mapping *mapping, uint64_t iova, uint64_t *next)
{
	*next = iova;
	for (dma_iommu_page *p = dma_iommu_pages; p; p = p->next) {
		uint64_t base = p->reserved ? p->batch->iova : p->iova;
		size_t size = p->reserved ? p->batch->size : PAGE_SIZE;

		if (p->domain != mapping->domain ||
		    !dma_ranges_overlap(iova, mapping->size, base, size))
			continue;
		if (base > UINT64_MAX - size)
			return ENOSPC;
		*next = MAX(*next, base + size);
	}
	return 0;
}

static int dma_noncontiguous_reserve(dma_coherent_mapping *mapping, size_t required)
{
	dma_iommu_batch *batch;
	uint64_t minimum = PAGE_SIZE, iova, next;
	uint64_t alignment = BIT(21), offset = page_to_phys(mapping->pages[0]) & (BIT(21) - 1);
	size_t count = mapping->page_count;
	uintn_t flags;
	int r;

	if (required > alignment || (offset & (required - 1))) {
		alignment = required;
		offset = 0;
	}
	mapping->domain = iommu_device_domain(mapping->dev);
	if (!mapping->domain)
		return ENOTSUP;
	if (count > (SIZE_MAX - sizeof(*batch)) / sizeof(batch->pages[0]))
		return EOVERFLOW;
	batch = zalloc(sizeof(*batch) + count * sizeof(batch->pages[0]));
	if (!batch)
		return ENOMEM;
	for (;;) {
		iova = round_down(minimum, alignment) + offset;
		if (iova < minimum) {
			if (iova > UINT64_MAX - alignment) {
				r = ENOSPC;
				goto retry_space;
			}
			iova += alignment;
		}
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		r = dma_noncontiguous_next(mapping, iova, &next);
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (r)
			goto retry_space;
		if (next != iova) {
			minimum = next;
			continue;
		}
		r = iommu_find_iova_device(mapping->dev, iova, dma_coherent_mask(mapping->dev),
					   mapping->size, &iova);
		if (r)
			goto retry_space;
		if ((iova & (alignment - 1)) != offset) {
			minimum = iova;
			continue;
		}
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		r = dma_noncontiguous_next(mapping, iova, &next);
		if (!r && next == iova)
			r = iommu_reserved_iova_next(mapping->domain, iova,
						     mapping->size, &next);
		if (!r && next == iova) {
			batch->iova = iova;
			batch->size = mapping->size;
			for (size_t i = 0; i < count; i++) {
				dma_iommu_page *p = &batch->pages[i];

				p->dev = mapping->dev;
				p->domain = mapping->domain;
				p->iova = iova + i * PAGE_SIZE;
				p->paddr = page_to_phys(mapping->pages[i]);
				p->refs = 1;
				p->reserved = true;
				p->batch = batch;
				dma_iommu_link_locked(p);
			}
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (r)
			goto retry_space;
		if (next == iova)
			break;
		minimum = next;
		continue;
retry_space:
		if (r == ENOSPC && alignment != required) {
			alignment = required;
			offset = 0;
			minimum = PAGE_SIZE;
			continue;
		}
		free(batch);
		return r;
	}
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->dma = iova;
	mapping->batch = batch;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return 0;
}

static int dma_noncontiguous_unmap(dma_coherent_mapping *mapping)
{
	while(mapping->unmapped<mapping->mapped){
		size_t remaining=mapping->mapped-mapping->unmapped,done;
		uintn_t flags;
		if (!iommu_device_is_attached(mapping->dev) ||
		    iommu_device_dma_direct(mapping->dev))
			return EBUSY;
		done = iommu_unmap_device(mapping->dev, mapping->dma + mapping->unmapped,
					 remaining);
		if (!done || done > remaining || done % PAGE_SIZE)
			return EIO;
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		mapping->unmapped += done;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	}
	dma_noncontiguous_unreserve(mapping);
	return 0;
}

static int dma_noncontiguous_shutdown(device *dev)
{
	dma_coherent_mapping *mapping;
	uintn_t flags;
	int r;

	for (;;) {
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		for (mapping = dma_coherent_mappings; mapping; mapping = mapping->next)
			if (mapping->dev == dev && mapping->pages && mapping->batch)
				break;
		if (!mapping) {
			spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
			return 0;
		}
		if (mapping->busy || mapping->map_inflight || mapping->aliases) {
			spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
			return EBUSY;
		}
		mapping->busy = true;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		r = dma_noncontiguous_unmap(mapping);
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		mapping->busy = false;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		if (r)
			return r;
	}
}

static void dma_noncontiguous_free_pages(dma_coherent_mapping *mapping)
{
	if (mapping->cpu)
		vfree(mapping->cpu);
	for (size_t i = 0; i < mapping->page_count; i++) {
		if (mapping->uncached)
			cache_inv_data(page_to_virt(mapping->pages[i]), PAGE_SIZE);
		free_pages(mapping->pages[i], 0);
	}
	free(mapping->pages);
	free(mapping->physical_pages);
}

static void dma_sort_pages(page **pages, size_t count)
{
	size_t begin = count / 2, end = count, steps = 0;

	while (end > 1) {
		size_t root;
		page *value;

		if (begin) {
			root = --begin;
			value = pages[root];
		} else {
			value = pages[--end];
			pages[end] = pages[0];
			root = 0;
		}
		while (root < end / 2) {
			size_t child = root * 2 + 1;

			if (child + 1 < end &&
			    page_to_pfn(pages[child]) < page_to_pfn(pages[child + 1]))
				child++;
			if (page_to_pfn(value) >= page_to_pfn(pages[child]))
				break;
			pages[root] = pages[child];
			root = child;
		}
		pages[root] = value;
		if (!(++steps & 255U))
			task_yield_if_safe();
	}
}

static void *dma_alloc_noncontiguous_aligned(device *dev, size_t size, dma_addr_t *dma,
					   unsigned attrs, size_t alignment)
{
	dma_coherent_mapping *mapping;
	dma_sg *sg;
	memory_map_flags cpu_flags = { .num = MEM_FLAG_RW };
	size_t count, mapped = 0;
	unsigned int entries = 0, prot = IOMMU_READ | IOMMU_WRITE | IOMMU_NOEXEC;
	uintn_t flags;
	bool coherent;
	iommu_map_stats stats;
	uint64_t start, allocated, zeroed, reserved;
	uint64_t frequency = dma_alloc_timing ? timer_read_freq() : 0;
	int r = ENOMEM;

	if (dma)
		*dma = UINT64_MAX;
	if (attrs & ~DMA_ATTR_SKIP_ZEROING) {
		SETERR(EINVAL);
		return NULL;
	}
	if (!iommu_device_is_attached(dev) || iommu_device_dma_direct(dev))
		return dma_alloc_coherent(dev, size, dma);
	if (dma)
		*dma = UINT64_MAX;
	start = timer_read_tick();
	if (!dma || !size || size > SIZE_MAX - (PAGE_SIZE - 1)) {
		SETERR(EINVAL);
		return NULL;
	}
	if (__atomic_load_n(&dev->dma_stopped, __ATOMIC_ACQUIRE)) {
		SETERR(ESHUTDOWN);
		return NULL;
	}
	count = round_up(size, PAGE_SIZE) / PAGE_SIZE;
	if (count > UINT_MAX || count > SIZE_MAX / sizeof(*sg)) {
		SETERR(EOVERFLOW);
		return NULL;
	}
	mapping = zalloc(sizeof(*mapping));
	if (!mapping)
		return NULL;
	mapping->pages = calloc(count, sizeof(*mapping->pages));
	mapping->physical_pages = calloc(count, sizeof(*mapping->physical_pages));
	sg = calloc(count, sizeof(*sg));
	if (!mapping->pages || !mapping->physical_pages || !sg)
		goto private_fail;
	coherent = dma_is_coherent(dev);
	if (coherent)
		prot |= IOMMU_CACHE;
	else
		cpu_flags.num |= MEM_FLAG_UNCACHED;
	mapping->uncached = !coherent;
	for (size_t i = 0; i < count; i++) {
		page *p = alloc_pages(0);
		uint64_t physical;

		if (!p)
			goto private_fail;
		mapping->pages[mapping->page_count++] = p;
		physical = page_to_phys(p);
		if (!coherent)
			cache_wb_inv_data(page_to_virt(p), PAGE_SIZE);
		if (entries && sg[entries - 1].addr + sg[entries - 1].len == physical)
			sg[entries - 1].len += PAGE_SIZE;
		else
			sg[entries++] = (dma_sg) { .addr = physical, .len = PAGE_SIZE };
		if (!(i & 63U))
			task_yield_if_safe();
	}
	memcpy(mapping->physical_pages, mapping->pages, count * sizeof(*mapping->pages));
	dma_sort_pages(mapping->physical_pages, count);
	mapping->cpu = vmap_pages(mapping->pages, count, cpu_flags);
	if (!mapping->cpu)
		goto private_fail;
	mapping->dev = dev;
	mapping->dma = UINT64_MAX;
	mapping->size = count * PAGE_SIZE;
	mapping->translated = true;
	mapping->cpu_coherent = true;
	mapping->busy = true;
	allocated = timer_read_tick();
	if (attrs & DMA_ATTR_SKIP_ZEROING)
		memzero((uint8_t *)mapping->cpu + size, mapping->size - size);
	else
		memzero(mapping->cpu, mapping->size);
	zeroed = timer_read_tick();
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->next = dma_coherent_mappings;
	dma_coherent_mappings = mapping;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	r = dma_noncontiguous_reserve(mapping, alignment);
	reserved = timer_read_tick();
	if (!r)
		r = iommu_map_sg_device(dev, mapping->dma, sg, entries, prot, &mapped,
					frequency ? &stats : NULL);
	free(sg);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->mapped = mapped;
	if (!r && (mapping->closing || __atomic_load_n(&dev->dma_stopped, __ATOMIC_ACQUIRE)))
		r = EBUSY;
	mapping->failed_alloc = r != 0;
	mapping->closing |= r != 0;
	if (!r)
		mapping->busy = false;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	if (r) {
		(void)dma_coherent_retire(mapping);
		SETERR(r);
		return NULL;
	}
	*dma = mapping->dma;
	mem_barrier();
	if (frequency)
		dev_debug(dev, "DMA buffer bytes=%zu alloc=%llu zero=%llu reserve=%llu map=%llu flush=%llu us",
			 size, (unsigned long long)((allocated - start) * 1000000 / frequency),
			 (unsigned long long)((zeroed - allocated) * 1000000 / frequency),
			 (unsigned long long)((reserved - zeroed) * 1000000 / frequency),
			 (unsigned long long)stats.map_us, (unsigned long long)stats.flush_us);
	return mapping->cpu;
private_fail:
	free(sg);
	dma_noncontiguous_free_pages(mapping);
	free(mapping);
	SETERR(r);
	return NULL;
}

void *dma_alloc_noncontiguous_attrs(device *dev, size_t size, dma_addr_t *dma, unsigned attrs)
{
	return dma_alloc_noncontiguous_aligned(dev, size, dma, attrs, PAGE_SIZE);
}

void *dma_alloc_noncontiguous(device *dev, size_t size, dma_addr_t *dma)
{
	return dma_alloc_noncontiguous_attrs(dev, size, dma, 0);
}

static int dma_coherent_retire(dma_coherent_mapping *mapping)
{
	dma_coherent_mapping **at;
	uintn_t flags;
	int r;

	r = dma_coherent_unmap_checked(mapping);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	if (r) {
		mapping->busy = false;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return r;
	}
	/* Readers inspect the backing page array while holding this lock. */
	for (at = &dma_coherent_mappings; *at && *at != mapping; at = &(*at)->next)
		;
	assert(*at == mapping);
	*at = mapping->next;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	mem_barrier();
	if (mapping->pages)
		dma_noncontiguous_free_pages(mapping);
	else {
		if (mapping->uncached)
			cache_inv_data(mapping->backing, mapping->size);
		if (mapping->cpu != mapping->backing)
			vfree(mapping->cpu);
		mm_mem_free(mapping->backing);
	}
	free(mapping);
	return 0;
}

int dma_free_coherent_checked(device *dev, size_t size, void *cpu, dma_addr_t dma)
{
	dma_coherent_mapping *mapping;
	uintn_t flags;

	(void)size;
	if (!cpu)
		return 0;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (mapping = dma_coherent_mappings; mapping; mapping = mapping->next)
		if (mapping->dev == dev && mapping->cpu == cpu && mapping->dma == dma)
			break;
	if (!mapping) {
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return ENOENT;
	}
	mapping->closing = true;
	if (mapping->busy || mapping->map_inflight || mapping->views || mapping->aliases) {
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return EBUSY;
	}
	mapping->busy = true;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return dma_coherent_retire(mapping);
}

int dma_cleanup_failed_coherent(device *dev)
{
	dma_coherent_mapping *mapping;
	uintn_t flags;
	int r;

	for (;;) {
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		for (mapping = dma_coherent_mappings; mapping; mapping = mapping->next)
			if (mapping->dev == dev && mapping->failed_alloc)
				break;
		if (!mapping) {
			spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
			return 0;
		}
		if (mapping->busy || mapping->map_inflight || mapping->views || mapping->aliases) {
			spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
			return EBUSY;
		}
		mapping->closing = true;
		mapping->busy = true;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		r = dma_coherent_retire(mapping);
		if (r)
			return r;
	}
}

void dma_free_coherent(device *dev, size_t size, void *cpu, dma_addr_t dma)
{
	(void)dma_free_coherent_checked(dev, size, cpu, dma);
}

static dma_addr_t dma_noncontiguous_alias(dma_coherent_mapping *mapping, void *cpu,
					 size_t size, dma_direction dir)
{
	dma_coherent_alias *alias;
	dma_addr_t address = mapping->dma + ((uintptr_t)cpu - (uintptr_t)mapping->cpu);
	uint64_t mask = dma_streaming_mask(mapping->dev);
	uintn_t flags;
	int r = 0;

	if (address > mask || size - 1 > mask - address) {
		SETERR(EOVERFLOW);
		return UINT64_MAX;
	}
	alias = zalloc(sizeof(*alias));
	if (!alias)
		return UINT64_MAX;
	alias->dma = address;
	alias->size = size;
	alias->direction = dir;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	if (mapping->closing)
		r = EBUSY;
	else {
		alias->next = mapping->aliases;
		mapping->aliases = alias;
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	if (r) {
		free(alias);
		SETERR(r);
		return UINT64_MAX;
	}
	mem_barrier();
	return address;
}

static dma_addr_t dma_map_rejected(device*dev,void*cpu,size_t size,dma_direction dir,
	const char*reason,int error){
	static unsigned reports;
	if(__atomic_fetch_add(&reports,1U,__ATOMIC_RELAXED)<16U)
		log_debug("DMA map rejected: %s device %s CPU %p length %zu direction %u errno %d",
			reason,dev?dev->id:"none",cpu,size,(unsigned)dir,error);
	SETERR(error);
	return UINT64_MAX;
}

dma_addr_t dma_map_single(device *dev, void *cpu, size_t size, dma_direction dir)
{
	dma_coherent_mapping *cpu_pin, *physical_pin;
	dma_coherent_alias *alias = NULL;
	uint64_t mask = dma_streaming_mask(dev);
	uintn_t phys, flags;
	dma_addr_t address;
	const char*reason="physical coherent alias";
	int r;

	if (dev && __atomic_load_n(&dev->dma_stopped, __ATOMIC_ACQUIRE)) {
		return dma_map_rejected(dev,cpu,size,dir,"stopped",ESHUTDOWN);
	}
	if (!cpu || !size) {
		return dma_map_rejected(dev,cpu,size,dir,"buffer/length",EINVAL);
	}
	r = dma_coherent_map_begin(dev, cpu, 0, false, size, &cpu_pin);
	if (r) {
		return dma_map_rejected(dev,cpu,size,dir,"CPU coherent alias",r);
	}
	if (cpu_pin && cpu_pin->pages) {
		dma_addr_t address = dma_noncontiguous_alias(cpu_pin, cpu, size, dir);

		dma_coherent_map_end(cpu_pin);
		if(address==UINT64_MAX){
			int error=errno;
			return dma_map_rejected(dev,cpu,size,dir,"noncontiguous alias",error);
		}
		return address;
	}
	phys = mm_virt_to_phys((uintn_t)cpu);
	if (phys == UINTN_MAX || phys > mask || size - 1U > mask - phys) {
		dma_coherent_map_end(cpu_pin);
		return dma_map_rejected(dev,cpu,size,dir,"physical address/mask",
			phys==UINTN_MAX?EFAULT:EOVERFLOW);
	}
	address = phys;
	r = dma_coherent_map_begin(dev, cpu, phys, true, size, &physical_pin);
	if (r)
		goto out;
	if (physical_pin) {
		reason="coherent alias allocation";
		alias = zalloc(sizeof(*alias));
		if (!alias) {
			r = ENOMEM;
			goto physical_out;
		}
		alias->dma = phys;
		alias->size = size;
		alias->direction = dir;
	}
	dma_for_device(dev, cpu, size, dir);
	reason="IOMMU";
	if (dma_iommu_outside_aperture(dev, phys, size))
		r = dma_iommu_map_translated(dev, phys, size, &address);
	else
		r = dma_iommu_map_range(dev, phys, size);
	if (!r && alias)
		alias->dma = address;
	if (!r && alias) {
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		alias->next = physical_pin->aliases;
		physical_pin->aliases = alias;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		alias = NULL;
	}
	free(alias);
physical_out:
	dma_coherent_map_end(physical_pin);
out:
	dma_coherent_map_end(cpu_pin);
	if(r)return dma_map_rejected(dev,cpu,size,dir,reason,r);
	return address;
}

void dma_unmap_single(device *dev, dma_addr_t dma, size_t size, dma_direction dir)
{
	bool owned;

	if (dma_coherent_alias_unmap(dev, dma, size, dir, &owned) || owned)
		return;
	dma_sync_single_for_cpu(dev, dma, size, dir);
	dma_iommu_unmap_range(dev, dma, size);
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
