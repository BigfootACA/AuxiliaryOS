/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct and translated DMA support
 */

#include "iova-index.h"
#include "range-index.h"
#include <kernel/mm/page.h>
#include <kernel/time/timer.h>
#include <kernel/core/cmdline.h>
#include <kernel/task/task.h>
#include <kernel/soc/dma-buffer.h>

static uint32_t dma_alloc_timing;
static uint32_t dma_map_trace;
REGISTER_CMDLINE(dma_map_trace){
	.key="dma_map_trace=",.type=cmd_cb_unsigned,
	.target.uint32=&dma_map_trace,.val_len=sizeof(dma_map_trace),
	.max.uint32=1,
};
REGISTER_CMDLINE(dma_alloc_timing){
	.key="dma_alloc_timing=",.type=cmd_cb_unsigned,
	.target.uint32=&dma_alloc_timing,.val_len=sizeof(dma_alloc_timing),
	.max.uint32=1,
};

spinlock dma_devices_lock=spinlock_initiator;
dma_device*dma_devices;
static dma_iommu_test_hook dma_iommu_test;
static void*dma_iommu_test_data;

void dma_iommu_test_set_hook(dma_iommu_test_hook hook,void*data){
	dma_iommu_test=hook;
	dma_iommu_test_data=data;
}

static void dma_iommu_test_notify(device*dev,dma_iommu_test_event event){
	dma_iommu_test_hook hook=dma_iommu_test;
	if(hook)hook(dev,event,dma_iommu_test_data);
}

typedef struct dma_coherent_mapping dma_coherent_mapping;
typedef struct dma_coherent_alias dma_coherent_alias;

struct dma_iommu_batch{
	/* Pin before dma_iommu_lock; unpublish and unlock before dropping the pin.
	 * Provider callbacks run outside the DMA ledger lock. */
	iommu_domain_pin*domain_pin;
	bool unmapping;
	/* A streaming buffer remapped into the aperture: its IOVA is private to the domain. */
	bool streaming;
	size_t live;
	uint64_t iova;
	size_t size;
	/* One for each page, or a single one for a whole reserved range. */
	dma_iommu_page pages[];
};

struct dma_coherent_alias {
	dma_coherent_alias *prev, *next;
	dma_range in_dma;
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
	uint64_t physical;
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
	dma_range in_dma,in_cpu,in_backing,in_physical;
	dma_coherent_mapping*prev,*next,*scattered_next;
};

static spinlock dma_iommu_lock=spinlock_initiator;
static spinlock dma_coherent_lock=spinlock_initiator;
static dma_coherent_mapping*dma_coherent_mappings;
/*
 * The addresses of the mappings that succeeded and of their streaming aliases,
 * by device; under dma_coherent_lock.
 */
static avl_root coherent_dma;
/*
 * The memory of every mapping on the list, whosever it is: its CPU buffer and
 * a second CPU view of it by address, and its pages by physical address.  The
 * pages of a noncontiguous mapping are not in these; those mappings have a list.
 */
static avl_root coherent_cpu, coherent_physical;
static dma_coherent_mapping *dma_coherent_scattered;

/* The CPU side is final here; the DMA address may not be. */
static void dma_coherent_link(dma_coherent_mapping *mapping)
{
	mapping->next = dma_coherent_mappings;
	if (mapping->next)
		mapping->next->prev = mapping;
	dma_coherent_mappings = mapping;
	dma_range_insert(&coherent_cpu, &mapping->in_cpu, NULL, (uintptr_t)mapping->cpu,
			 mapping->size, mapping, NULL);
	if (mapping->pages) {
		mapping->scattered_next = dma_coherent_scattered;
		dma_coherent_scattered = mapping;
		return;
	}
	if (mapping->backing != mapping->cpu)
		dma_range_insert(&coherent_cpu, &mapping->in_backing, NULL,
				 (uintptr_t)mapping->backing, mapping->size, mapping, NULL);
	dma_range_insert(&coherent_physical, &mapping->in_physical, NULL, mapping->physical,
			 mapping->size, mapping, NULL);
}

static void dma_coherent_unlink(dma_coherent_mapping *mapping)
{
	dma_coherent_mapping **at;

	if (mapping->prev)
		mapping->prev->next = mapping->next;
	else
		dma_coherent_mappings = mapping->next;
	if (mapping->next)
		mapping->next->prev = mapping->prev;
	dma_range_erase(&coherent_dma, &mapping->in_dma);
	dma_range_erase(&coherent_cpu, &mapping->in_cpu);
	dma_range_erase(&coherent_cpu, &mapping->in_backing);
	dma_range_erase(&coherent_physical, &mapping->in_physical);
	if (!mapping->pages)
		return;
	for (at = &dma_coherent_scattered; *at && *at != mapping; at = &(*at)->scattered_next)
		dma_count_step();
	assert(*at == mapping);
	*at = mapping->scattered_next;
}

/* range, or the first after it that is a CPU buffer holding the byte at. */
static dma_range *dma_coherent_buffer(dma_range *range, uint64_t at)
{
	while (range && range != &((dma_coherent_mapping *)range->owner)->in_cpu)
		range = dma_range_next(range, at, at);
	return range;
}

static dma_range *dma_coherent_buffer_first(const void *cpu)
{
	uint64_t at = (uintptr_t)cpu;

	return dma_coherent_buffer(dma_range_first(&coherent_cpu, NULL, at, at), at);
}

static dma_range *dma_coherent_buffer_next(dma_range *range, const void *cpu)
{
	uint64_t at = (uintptr_t)cpu;

	return dma_coherent_buffer(dma_range_next(range, at, at), at);
}

static void dma_coherent_publish(dma_coherent_mapping *mapping)
{
	dma_range_insert(&coherent_dma, &mapping->in_dma, mapping->dev, mapping->dma,
			 mapping->size, mapping, NULL);
}

static void dma_coherent_alias_link(dma_coherent_mapping *mapping, dma_coherent_alias *alias)
{
	alias->next = mapping->aliases;
	if (alias->next)
		alias->next->prev = alias;
	mapping->aliases = alias;
	dma_range_insert(&coherent_dma, &alias->in_dma, mapping->dev, alias->dma,
			 alias->size, mapping, alias);
}

static void dma_coherent_alias_drop(dma_coherent_mapping *mapping, dma_coherent_alias *alias)
{
	dma_range_erase(&coherent_dma, &alias->in_dma);
	if (alias->prev)
		alias->prev->next = alias->next;
	else
		mapping->aliases = alias->next;
	if (alias->next)
		alias->next->prev = alias->prev;
}

int dma_iommu_visit_iova(const iommu_domain*domain,device*consumer,
	dma_iova_visitor visit,void*context,uint64_t*pages){
	uintn_t flags=spinlock_lock_irqsave(&dma_iommu_lock);
	int r=0;
	*pages=0;
	for(dma_iommu_page*p=dma_iova_first(domain,0);p;p=dma_iova_next(p)){
		if(p->dev==consumer)(*pages)+=p->size/PAGE_SIZE;
		if(visit&&(r=visit(context,p->iova,p->iova+p->size-1U)))break;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return r;
}

static bool range_contains(uint64_t base,size_t span,uint64_t at,size_t size);
static int dma_coherent_retire(dma_coherent_mapping *mapping);
static int dma_noncontiguous_unmap(dma_coherent_mapping *mapping);
static int dma_noncontiguous_shutdown(device *dev);
static void *dma_alloc_noncontiguous_aligned(device *dev, size_t size, dma_addr_t *dma,
					   unsigned int attrs, size_t alignment,
						   bool preserve_order);

bool dma_device_has_mappings(device*dev){
	dma_coherent_mapping*mapping;
	dma_iommu_page*page;
	uintn_t flags;
	bool found=false;
	if(!dev)return false;
	if(dma_stream_has_mappings(dev))return true;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(mapping=dma_coherent_mappings;mapping;mapping=mapping->next)
		if(mapping->dev==dev){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(found)return true;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	page=dma_iova_device_first(dev);
	found=page&&page->dev==dev;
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
	/* Any address above that of a device finds the next one. */
	for(dma_iommu_page*p=dma_iova_device_first(NULL);p;
		p=dma_iova_device_first((device*)((uintptr_t)p->dev+1U)))
		if(p->dev&&!covered(p->dev,context))
			translated_count=dma_handoff_note_owner(translated,translated_count,p->dev);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	for(size_t i=0;i<coherent_count;i++)
		log_warn("DMA owner %s has no handoff participant", coherent[i]->id);
	for(size_t i=0;i<translated_count;i++)
		log_warn("IOMMU DMA owner %s has no handoff participant", translated[i]->id);
	return dma_stream_check_coverage(covered,context)||coherent_count||
		translated_count?ENOTSUP:0;
}

static bool dma_range_holds(const dma_range*range,uint64_t at,size_t size){
	return range_contains(range->start,range->end-range->start+1,at,size);
}

bool dma_is_coherent_allocation(device*dev,dma_addr_t dma,size_t size){
	dma_range*range;
	uintn_t flags;
	bool found;
	if(!dev||!size)return false;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	/* A range that holds all of the bytes holds the first of them. */
	for(range=dma_range_first(&coherent_dma,dev,dma,dma);range;
		range=dma_range_next(range,dma,dma))
		if(dma_range_holds(range,dma,size))break;
	found=range!=NULL;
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
	int r=dma_iova_overlap(domain,start,size)?EBUSY:commit(context);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	return r;
}

static bool dma_backing_overlap(dma_coherent_mapping *mapping, void *cpu,
				uint64_t physical, bool physical_valid, size_t size)
{
	if (!mapping->pages)
		return dma_ranges_overlap((uintptr_t)cpu, size, (uintptr_t)mapping->backing,
					  mapping->size) ||
		       (physical_valid && dma_ranges_overlap(physical, size, mapping->physical,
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

/* A mapping may be met by several of its ranges; a second one may not. */
static int dma_coherent_claim(dma_coherent_mapping *mapping, device *dev,
			      dma_coherent_mapping **found)
{
	/* Cross-device sharing needs separate allocation lifetime tracking. */
	if (mapping->closing || mapping->busy || mapping->dev != dev ||
	    (*found && *found != mapping))
		return EBUSY;
	*found = mapping;
	return 0;
}

static int dma_coherent_claim_ranges(const avl_root *root, uint64_t at, size_t size,
				     device *dev, dma_coherent_mapping **found)
{
	uint64_t last = dma_range_last(at, size);
	int r = 0;

	for (dma_range *range = dma_range_first(root, NULL, at, last); range && !r;
	     range = dma_range_next(range, at, last))
		r = dma_coherent_claim(range->owner, dev, found);
	return r;
}

/* Whether the one mapping that a buffer overlaps also holds all of it. */
static int dma_coherent_holds(const dma_coherent_mapping *mapping, void *cpu,
			      uint64_t physical, bool physical_valid, size_t size)
{
	bool held;

	if (mapping->pages)
		held = range_contains((uintptr_t)mapping->cpu, mapping->size, (uintptr_t)cpu, size);
	else if (physical_valid)
		held = range_contains(mapping->physical, mapping->size, physical, size);
	else
		held = range_contains((uintptr_t)mapping->cpu, mapping->size,
				      (uintptr_t)cpu, size) ||
		       range_contains((uintptr_t)mapping->backing, mapping->size,
				      (uintptr_t)cpu, size);
	return held ? 0 : EINVAL;
}

/* The mapping, if any, that a buffer to be streamed is part of. */
static int dma_coherent_find_overlap(device *dev, void *cpu, uint64_t physical,
				     bool physical_valid, size_t size,
				     dma_coherent_mapping **found)
{
	int r;

	*found = NULL;
	r = dma_coherent_claim_ranges(&coherent_cpu, (uintptr_t)cpu, size, dev, found);
	if (!r && physical_valid)
		r = dma_coherent_claim_ranges(&coherent_physical, physical, size, dev, found);
	for (dma_coherent_mapping *mapping = dma_coherent_scattered; mapping && !r;
	     mapping = mapping->scattered_next) {
		dma_count_step();
		if (dma_backing_overlap(mapping, cpu, physical, physical_valid, size))
			r = dma_coherent_claim(mapping, dev, found);
	}
	if (!r && *found)
		r = dma_coherent_holds(*found, cpu, physical, physical_valid, size);
	return r;
}

static int dma_coherent_map_begin(device *dev, void *cpu, uint64_t physical,
				  bool physical_valid, size_t size, dma_coherent_mapping **pin)
{
	dma_coherent_mapping *found;
	uintn_t flags;
	int r;

	*pin = NULL;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	r = dma_coherent_find_overlap(dev, cpu, physical, physical_valid, size, &found);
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
	dma_coherent_mapping*mapping=NULL;
	dma_buffer_view*view;
	uintn_t flags;
	int r=ENOENT;
	if(!dev||!cpu||!size||!out)return EINVAL;
	*out=NULL;
	if(size>SIZE_MAX-(PAGE_SIZE-1))return EOVERFLOW;
	if(!(view=zalloc(sizeof(*view))))return ENOMEM;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(dma_range*range=dma_coherent_buffer_first(cpu);range;
		range=dma_coherent_buffer_next(range,cpu)){
		mapping=range->owner;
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
	dma_range *range;
	uintn_t flags;
	bool found;

	if (!cpu || !size)
		return false;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (range = dma_coherent_buffer_first(cpu); range;
	     range = dma_coherent_buffer_next(range, cpu)) {
		const dma_coherent_mapping *m = range->owner;

		if (m->cpu_coherent && m->dev == dev &&
		    range_contains((uintn_t)m->cpu, m->size, (uintn_t)cpu, size))
			break;
	}
	found = range != NULL;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return found;
}

bool dma_coherent_is_cpu_coherent(device*dev,const void*cpu){
	return dma_coherent_cpu_range(dev,cpu,1);
}

/* Whether an alias of this mapping, and not of another, holds the range. */
static bool dma_coherent_alias_holds(const dma_coherent_mapping*mapping,dma_addr_t dma,
	size_t size){
	for(dma_range*range=dma_range_first(&coherent_dma,mapping->dev,dma,dma);range;
		range=dma_range_next(range,dma,dma))
		if(range->item&&range->owner==mapping&&dma_range_holds(range,dma,size))
			return true;
	return false;
}

int dma_sync_coherent(device*dev,const void*cpu,dma_addr_t dma,size_t size){
	uintn_t flags;
	bool owned=false;
	if(!dev||!cpu||!size)return EINVAL;
	flags=spinlock_lock_irqsave(&dma_coherent_lock);
	for(dma_range*range=dma_coherent_buffer_first(cpu);range&&!owned;
		range=dma_coherent_buffer_next(range,cpu)){
		const dma_coherent_mapping*mapping=range->owner;
		if(mapping->dev==dev&&mapping->cpu_coherent&&
			range_contains((uintn_t)mapping->cpu,mapping->size,(uintn_t)cpu,size))
			owned=range_contains(mapping->dma,mapping->size,dma,size)||
				dma_coherent_alias_holds(mapping,dma,size);
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock,flags);
	if(!owned)return EXDEV;
	mem_barrier();
	return 0;
}

static bool dma_coherent_dma_range(device *dev, dma_addr_t dma, size_t size)
{
	dma_range *range;
	uintn_t flags;
	bool found;

	if (!size)
		return false;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (range = dma_range_first(&coherent_dma, dev, dma, dma); range;
	     range = dma_range_next(range, dma, dma)) {
		const dma_coherent_mapping *m = range->owner;

		if (m->cpu_coherent && dma_range_holds(range, dma, size))
			break;
	}
	found = range != NULL;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return found;
}

/* What the other users of this translation still need. */
static unsigned dma_iommu_mapping_prot_locked(
	dma_iommu_mapping*mapping,const dma_iommu_page*exclude
){
	unsigned prot=0;
	for(dma_iommu_page*page=dma_iova_first(mapping->domain,mapping->iova);
		page&&page->iova==mapping->iova;page=dma_iova_next(page))
		if(page!=exclude&&page->mapping==mapping&&page->refs)prot|=page->prot;
	return prot;
}

static int dma_iommu_remap(
	iommu_domain_pin*pin,dma_iommu_mapping*mapping,unsigned prot
){
	return iommu_remap_guarded(pin,mapping->iova,mapping->paddr,PAGE_SIZE,
		mapping->prot,prot);
}

static dma_iommu_page*dma_iommu_find_locked(device*dev,uint64_t iova){
	dma_iommu_page*page=dma_iova_device_overlap(dev,iova,PAGE_SIZE);
	return page&&(iova-page->iova)%PAGE_SIZE==0?page:NULL;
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

static int dma_iommu_check_identity(
	const iommu_domain*domain,iommu_domain_pin*pin,uint64_t start,size_t size
){
	uint64_t next;
	int r=iommu_reserved_iova_next_pinned(domain,pin,start,size,&next);
	/* A reservation reaching the end of the address space still just blocks this alias. */
	if(r==ENOSPC||(!r&&next!=start))return EBUSY;
	return r;
}

static int dma_iommu_map_page(
	device*dev,const iommu_domain*pinned_domain,iommu_domain_pin*pinned_pin,
	uint64_t iova,uint64_t paddr,unsigned prot
){
	const iommu_domain*domain=pinned_domain;
	iommu_domain_pin*domain_pin=pinned_pin;
	dma_iommu_page*page=NULL,*allocated_page=NULL,*used;
	dma_iommu_mapping*mapping=NULL,*allocated_mapping=NULL;
	bool own_pin=false;
	unsigned target;
	uintn_t flags;
	int r;
	if(!domain_pin){
		if((r=iommu_device_domain_pin(dev,&domain,&domain_pin))!=0)return r;
		own_pin=true;
		dma_iommu_test_notify(dev,DMA_IOMMU_TEST_DOMAIN_PINNED);
	}else if(!domain)return EINVAL;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		if((r=dma_iommu_check_identity(domain,domain_pin,iova,PAGE_SIZE))){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			free(allocated_page);
			free(allocated_mapping);
			if(own_pin)iommu_domain_pin_put(domain_pin);
			return r;
		}
		if(!allocated_page){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			if(!(allocated_page=zalloc(sizeof(*allocated_page)))){
				r=ENOMEM;
				goto out;
			}
			continue;
		}
		used=dma_iova_overlap(domain,iova,PAGE_SIZE);
		if(used&&(used->reserved||used->iova!=iova)){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			r=EBUSY;
			goto out;
		}
		if((page=dma_iommu_find_locked(dev,iova))){
			dma_iommu_mapping*found;
			if(page->changing)goto wait;
			if(page->paddr!=paddr){r=EBUSY;goto fail;}
			if(!(found=page->mapping)){r=EIO;goto fail;}
			target=page->prot|prot;
			if(target==page->prot){
				if(page->refs==UINT_MAX||found->refs==UINT_MAX){r=EOVERFLOW;goto fail;}
				page->refs++,found->refs++;
				spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
				r=0;
				goto out;
			}
			if(found->changing)goto wait;
			page->changing=true;
			found->changing=true;
			unsigned target_mapping=found->prot|prot;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			r=iommu_owned_get_guarded(domain_pin,iova,paddr);
			if(!r&&target_mapping!=found->prot){
				r=dma_iommu_remap(domain_pin,found,target_mapping);
				if(r)(void)iommu_unmap_pinned_device(dev,domain,domain_pin,iova,PAGE_SIZE);
			}
			flags=spinlock_lock_irqsave(&dma_iommu_lock);
			if(r){
				page->changing=false;
				found->changing=false;
				goto fail;
			}
			page->prot=target;
			page->refs++;
			found->prot=target_mapping;
			found->refs++;
			page->changing=false;
			found->changing=false;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			r=0;
			goto out;
		}
		if(used){
			mapping=used->mapping;
			unsigned target_mapping;
			if(mapping->changing)goto wait;
			if(mapping->paddr!=paddr){r=EBUSY;goto fail;}
			if(mapping->refs==UINT_MAX){r=EOVERFLOW;goto fail;}
			target_mapping=mapping->prot|prot;
			mapping->changing=true;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			r=iommu_owned_get_guarded(domain_pin,iova,paddr);
			if(!r&&target_mapping!=mapping->prot){
				r=dma_iommu_remap(domain_pin,mapping,target_mapping);
				if(r)(void)iommu_unmap_pinned_device(dev,domain,domain_pin,iova,PAGE_SIZE);
			}
			flags=spinlock_lock_irqsave(&dma_iommu_lock);
			if(r){mapping->changing=false;goto fail;}
			mapping->prot=target_mapping;
			page=allocated_page,allocated_page=NULL;
			page->dev=dev,page->domain=domain,page->mapping=mapping;
			page->iova=iova,page->size=PAGE_SIZE;
			page->paddr=paddr,page->prot=prot,page->refs=1;
			dma_iova_link(page);
			mapping->refs++;
			mapping->changing=false;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			r=0;
			goto out;
		}
		if(!allocated_mapping){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			if(!(allocated_mapping=zalloc(sizeof(*allocated_mapping)))){
				r=ENOMEM;
				goto out;
			}
			continue;
		}
		mapping=allocated_mapping,allocated_mapping=NULL;
		mapping->domain=domain,mapping->iova=iova,mapping->paddr=paddr;
		mapping->prot=prot,mapping->refs=1,mapping->changing=true;
		page=allocated_page,allocated_page=NULL;
		page->dev=dev,page->domain=domain,page->mapping=mapping;
		page->iova=iova,page->size=PAGE_SIZE;
		page->paddr=paddr,page->prot=prot,page->refs=1;
		page->changing=true;
		dma_iova_link(page);
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		r=iommu_map_pinned_device(dev,domain,domain_pin,iova,paddr,PAGE_SIZE,prot);
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		if(r)dma_iova_unlink(page);
		else{
			page->changing=false;
			mapping->changing=false;
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(r){
			free(page);
			free(mapping);
		}
		goto out;
wait:
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		cpu_relax();
		continue;
fail:
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
out:
		free(allocated_page);
		free(allocated_mapping);
		if(own_pin)iommu_domain_pin_put(domain_pin);
		return r;
	}
}

static dma_unmap_state dma_iommu_unmap_page_pinned(device*dev,const iommu_domain*domain,
	iommu_domain_pin*pin,uint64_t iova){
	dma_iommu_page*page;
	dma_iommu_mapping*mapping;
	unsigned target;
	uintn_t flags;
	int r=0;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		if(!(page=dma_iommu_find_locked(dev,iova))){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return DMA_UNMAP_NONE;
		}
		if(page->reserved){spinlock_unlock_irqrestore(&dma_iommu_lock,flags);return DMA_UNMAP_NONE;}
		if(page->changing){spinlock_unlock_irqrestore(&dma_iommu_lock,flags);cpu_relax();continue;}
		if(!(mapping=page->mapping)){WARN_ON(1);spinlock_unlock_irqrestore(&dma_iommu_lock,flags);return DMA_UNMAP_RETAINED;}
		if(mapping->changing){spinlock_unlock_irqrestore(&dma_iommu_lock,flags);cpu_relax();continue;}
		if(page->refs>1){
			if(!mapping->refs){WARN_ON(1);spinlock_unlock_irqrestore(&dma_iommu_lock,flags);return DMA_UNMAP_RETAINED;}
			page->refs--;mapping->refs--;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return DMA_UNMAP_DONE;
		}
		target=dma_iommu_mapping_prot_locked(mapping,page);
		page->changing=true;
		mapping->changing=true;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(target&&target!=mapping->prot)
			r=dma_iommu_remap(pin,mapping,target);
		if(!r)
			r=iommu_unmap_pinned_device(dev,domain,pin,iova,PAGE_SIZE)==PAGE_SIZE?0:EIO;
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		if(r){
			page->changing=false;
			mapping->changing=false;
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return DMA_UNMAP_RETAINED;
		}
		dma_iova_unlink(page);
		if(mapping->refs)mapping->refs--;
		if(target){
			mapping->prot=target;
			mapping->changing=false;
		}else WARN_ON(mapping->refs);
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		dma_iommu_page_free(page);
		if(!target)free(mapping);
		return DMA_UNMAP_DONE;
	}
}

static dma_unmap_state dma_iommu_unmap_page(device*dev,uint64_t iova){
	const iommu_domain*domain;
	iommu_domain_pin*pin;
	dma_unmap_state state;
	if(iommu_device_domain_pin(dev,&domain,&pin))return DMA_UNMAP_RETAINED;
	if(iommu_mapping_guard_lock(pin)){
		iommu_domain_pin_put(pin);
		return DMA_UNMAP_RETAINED;
	}
	state=dma_iommu_unmap_page_pinned(dev,domain,pin,iova);
	iommu_mapping_guard_unlock(pin);
	iommu_domain_pin_put(pin);
	return state;
}

/* Every IOMMU unmap ends with a full TLB flush, too costly to pay for each page
 * of a framebuffer: the device's pages go a contiguous IOVA run at a time. */
int dma_shutdown_unmap(device*dev){
	dma_iommu_page*page;
	uint64_t iova;
	uintn_t flags;
	int r;
	if(!dev||!__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))return EPERM;
	r=dma_stream_shutdown(dev);
	if(r)return r;
	if((r=dma_noncontiguous_shutdown(dev)))return r;
	for(;;){
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		page=dma_iova_device_first(dev);
		if(!page||page->dev!=dev){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return 0;
		}
		if(page->changing){
			spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
			return EBUSY;
		}
		iova=page->iova;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(dma_iommu_unmap_page(dev,iova)!=DMA_UNMAP_DONE)return EIO;
	}
}

static bool dma_iommu_range_available_locked(
	device*dev,const iommu_domain*domain,uint64_t start,size_t size
){
	return !dma_iova_overlap(domain,start,size)&&
		!dma_iova_device_overlap(dev,start,size);
}

static void dma_iommu_batch_link_locked(
	dma_iommu_batch*batch,device*dev,const iommu_domain*domain,
	uint64_t iova,uint64_t physical,unsigned prot,size_t count,
	dma_iommu_mapping**mappings
){
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=&batch->pages[index];
		dma_iommu_mapping*mapping=mappings[index];

		page->dev=dev;
		page->domain=domain;
		page->mapping=mapping;
		page->iova=iova+(uint64_t)index*PAGE_SIZE;
		page->size=PAGE_SIZE;
		page->paddr=physical+(uint64_t)index*PAGE_SIZE;
		page->prot=prot;
		page->refs=1;
		page->changing=true;
		page->batch=batch;
		mapping->domain=domain;
		mapping->iova=page->iova;
		mapping->paddr=page->paddr;
		mapping->prot=prot;
		mapping->refs=1;
		mapping->changing=true;
		dma_iova_link(page);
	}
}

#ifdef CONFIG_SELFTEST
static device*dma_iommu_batch_alloc_failure;

void dma_iommu_test_fail_batch_alloc(device*dev){
	__atomic_store_n(&dma_iommu_batch_alloc_failure,dev,__ATOMIC_RELEASE);
}
#endif

#ifdef CONFIG_FULL_SELFTEST
static int(*dma_iommu_map_test_hook)(device*dev,uint64_t iova,size_t size);
#endif

static int dma_iommu_map_test_notify(device*dev,uint64_t iova,size_t size){
#ifdef CONFIG_FULL_SELFTEST
	int(*hook)(device*,uint64_t,size_t)=
		__atomic_load_n(&dma_iommu_map_test_hook,__ATOMIC_ACQUIRE);
	if(hook){
		log_debug("DMA IOMMU selftest map hook at %#llx size %zu",
			(unsigned long long)iova,size);
		return hook(dev,iova,size);
	}
#else
	(void)dev;
	(void)iova;
	(void)size;
#endif
	return 0;
}

static int dma_iommu_map_batch(device*dev,const iommu_domain*domain,
	iommu_domain_pin*pin,
	uint64_t iova,uint64_t physical,size_t size,unsigned prot,
	const char*caller,bool*used,bool*reserved){
	dma_iommu_mapping**mappings;
	dma_iommu_batch*batch;
	size_t count=size/PAGE_SIZE;
	size_t bytes;
	uintn_t flags;
	bool fail_alloc=false;
	int r;
	*used=false,*reserved=false;
	if(count>(SIZE_MAX-sizeof(*batch))/sizeof(batch->pages[0])){
		r=EOVERFLOW;
		goto out;
	}
	bytes=sizeof(*batch)+count*sizeof(batch->pages[0]);
#ifdef CONFIG_SELFTEST
	device*failure=dev;
	fail_alloc=__atomic_compare_exchange_n(&dma_iommu_batch_alloc_failure,&failure,NULL,
		false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
#endif
	if(unlikely(!(batch=fail_alloc?NULL:zalloc(bytes)))){
		r=ENOMEM;
		goto out;
	}
	if(!(mappings=calloc(count,sizeof(*mappings)))){
		r=ENOMEM;
		free(batch);
		goto out;
	}
	r=ENOMEM;
	for(size_t index=0;index<count;index++)
		if(!(mappings[index]=zalloc(sizeof(*mappings[index]))))goto free_mappings;
	batch->live=count;
	batch->iova=iova;
	batch->size=size;
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	uint64_t next;
	r=iommu_reserved_iova_next_pinned(domain,pin,iova,size,&next);
	if(r||next!=iova){
		uint64_t reserved_start=0,reserved_end=0;
		char owner_id[64]={0};
		int detail=r==ENOSPC?iommu_reserved_iova_overlap(domain,iova,size,
			&reserved_start,&reserved_end,owner_id,sizeof(owner_id)):ENOENT;
		bool collision=(!r&&next!=iova)||(r==ENOSPC&&!detail);
		bool report=collision&&iova==physical&&iommu_reserved_iova_warn_once(dev);
		if(report&&detail==ENOENT)
			detail=iommu_reserved_iova_overlap(domain,iova,size,
				&reserved_start,&reserved_end,owner_id,sizeof(owner_id));
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		if(collision){
			*reserved=true;
			r=0;
			if(report){
				if(!detail)
					log_debug("DMA IOVA reserved collision: dev=%s caller=%s phys=%#llx-%#llx reserved-owner=%s reserved=%#llx-%#llx",
						dev->id,caller,(unsigned long long)physical,
						(unsigned long long)(physical+size-1U),owner_id,
						(unsigned long long)reserved_start,
						(unsigned long long)reserved_end);
				else
					log_debug("DMA IOVA reserved collision: dev=%s caller=%s phys=%#llx-%#llx reserved-after=%#llx error=%d",
						dev->id,caller,(unsigned long long)physical,
						(unsigned long long)(physical+size-1U),
						(unsigned long long)next,detail);
			}
		}
		goto free_mappings;
	}
	if(!dma_iommu_range_available_locked(dev,domain,iova,size)){
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		r=0;
		goto free_mappings;
	}
	dma_iommu_batch_link_locked(batch,dev,domain,iova,physical,prot,count,mappings);
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	*used=true;
	r=dma_iommu_map_test_notify(dev,iova,size);
	if(!r)r=iommu_map_pinned_device(dev,domain,pin,iova,physical,size,prot);
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=&batch->pages[index];
		if(r)dma_iova_unlink(page);
		else page->changing=mappings[index]->changing=false;
	}
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(!r){free(mappings);goto out;}
free_mappings:
	for(size_t index=0;index<count;index++)free(mappings[index]);
	free(mappings);
	free(batch);
out:
	return r;
}

#ifdef CONFIG_SELFTEST
int dma_iommu_test_reserved_map(device*dev,uint64_t iova,bool batch){
	const iommu_domain*domain;
	iommu_domain_pin*pin;
	bool used=false,reserved=false;
	int r;
	if((r=iommu_device_domain_pin(dev,&domain,&pin)))return r;
	dma_iommu_test_notify(dev,DMA_IOMMU_TEST_DOMAIN_PINNED);
	dma_iommu_test_notify(dev,DMA_IOMMU_TEST_MAP_STARTED);
	if((r=iommu_mapping_guard_lock(pin))){
		iommu_domain_pin_put(pin);
		return r;
	}
	if(batch){
		r=dma_iommu_map_batch(dev,domain,pin,iova,iova,PAGE_SIZE,IOMMU_READ,
			"selftest",&used,&reserved);
		if(!r&&reserved)r=EBUSY;
	}else r=dma_iommu_map_page(dev,domain,pin,iova,iova,IOMMU_READ);
	iommu_mapping_guard_unlock(pin);
	iommu_domain_pin_put(pin);
	return r;
}
#endif

/* NONE: not one batch, so it goes a page at a time. */
static dma_unmap_state dma_iommu_unmap_batch(device*dev,uint64_t start,size_t size){
	dma_iommu_batch*batch=NULL;
	dma_iommu_mapping**mappings=NULL;
	const iommu_domain*domain;
	iommu_domain_pin*pin;
	size_t count=size/PAGE_SIZE;
	size_t done=0,first=count,unmapped;
	uintn_t flags;
	bool eligible=true,resumed=false;
	if(!size||size%PAGE_SIZE)return DMA_UNMAP_NONE;
	if(iommu_device_domain_pin(dev,&domain,&pin))return DMA_UNMAP_NONE;
	if(iommu_mapping_guard_lock(pin)){iommu_domain_pin_put(pin);return DMA_UNMAP_NONE;}
	if(!(mappings=calloc(count,sizeof(*mappings)))){
		iommu_mapping_guard_unlock(pin);
		iommu_domain_pin_put(pin);
		return DMA_UNMAP_NONE;
	}
	flags=spinlock_lock_irqsave(&dma_iommu_lock);
	for(size_t index=0;index<count;index++){
		dma_iommu_page*page=dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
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
				free(mappings);
				iommu_mapping_guard_unlock(pin);
				iommu_domain_pin_put(pin);
				return DMA_UNMAP_RETAINED;
			}
		}
		if(!batch||page->batch!=batch||page->reserved||page->refs!=1U||
			page->changing!=resumed||!page->mapping||
			page->mapping->refs!=1U||page->mapping->changing!=resumed){
			eligible=false;
			break;
		}
	}
	if(eligible&&(!batch||__atomic_load_n(&batch->live,__ATOMIC_ACQUIRE)!=
		count-first))eligible=false;
	if(eligible&&!resumed)for(size_t index=first;index<count;index++){
		dma_iommu_page*page=dma_iommu_find_locked(dev,start+(uint64_t)index*PAGE_SIZE);
		page->changing=true;
		page->mapping->changing=true;
	}
	if(eligible)batch->unmapping=true;
	spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	if(!eligible){
		free(mappings);
		iommu_mapping_guard_unlock(pin);
		iommu_domain_pin_put(pin);
		return DMA_UNMAP_NONE;
	}
	done=first*PAGE_SIZE;
	while(done<size){
		first=done/PAGE_SIZE;
		size_t last;
		unmapped=iommu_unmap_pinned_device(dev,domain,pin,
			start+(uint64_t)done,size-done);
		if(!unmapped||unmapped>size-done||unmapped%PAGE_SIZE)break;
		last=(done+unmapped)/PAGE_SIZE;
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		for(size_t index=first;index<last;index++){
			dma_iommu_page*page=dma_iommu_find_locked(
				dev,start+(uint64_t)index*PAGE_SIZE
			);
			if(WARN_ON(!page||page->batch!=batch||!page->mapping))continue;
			mappings[index]=page->mapping;
			dma_iova_unlink(page);
		}
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
		done+=unmapped;
	}
	if(done==size){
		for(size_t index=0;index<count;index++)free(mappings[index]);
		free(batch);
	}else{
		for(size_t index=0;index<count;index++)if(mappings[index]){
			free(mappings[index]);
			dma_iommu_page_free(&batch->pages[index]);
		}
		/* Retain incomplete ranges so a repeat request resumes this batch. */
		flags=spinlock_lock_irqsave(&dma_iommu_lock);
		batch->unmapping=false;
		spinlock_unlock_irqrestore(&dma_iommu_lock,flags);
	}
	free(mappings);
	iommu_mapping_guard_unlock(pin);
	iommu_domain_pin_put(pin);
	return done==size?DMA_UNMAP_DONE:DMA_UNMAP_RETAINED;
}

static int dma_iommu_map_pages(
	device*dev,const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t iova,uint64_t physical,size_t size,unsigned prot
){
	size_t mapped=0;
	int r=dma_iommu_map_test_notify(dev,iova,size);
	if(r)return r;
	for(;mapped<size;mapped+=PAGE_SIZE)
		if((r=dma_iommu_map_page(dev,domain,pin,iova+mapped,
			physical+mapped,prot)))break;
	for(size_t offset=0;r&&offset<mapped;offset+=PAGE_SIZE)
		(void)dma_iommu_unmap_page_pinned(dev,domain,pin,iova+offset);
	return r;
}

static int dma_iommu_find_aligned_iova(
	const iommu_domain*domain,iommu_domain_pin*pin,uint64_t minimum,uint64_t limit,
	size_t size,size_t alignment,uint64_t offset,uint64_t*iova
){
	uint64_t mask=(uint64_t)alignment-1U;
	int r;
	for(;;){
		uint64_t remainder,delta;
		if((r=iommu_find_iova_pinned(domain,pin,minimum,limit,size,iova)))return r;
		remainder=*iova&mask;
		if(remainder==offset)return 0;
		delta=(offset-remainder)&mask;
		if(!delta||*iova>UINT64_MAX-delta)return ENOSPC;
		minimum=*iova+delta;
	}
}

int dma_iommu_map_range(device*dev,uint64_t paddr,size_t size,uint64_t limit,
	size_t alignment,const char*caller,dma_addr_t*dma){
	uint64_t start,last,iova,minimum,offset,alignment_offset;
	const iommu_domain*domain;
	iommu_domain_pin*pin;
	size_t mapped_size;
	unsigned prot=IOMMU_READ|IOMMU_WRITE|IOMMU_NOEXEC;
	bool batched,reserved,identity;
	int r;
	if(!dma)return EINVAL;
	*dma=paddr;
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev))return 0;
	if(unlikely(!size||paddr>UINT64_MAX-(size-1)))return EOVERFLOW;
	if(alignment<PAGE_SIZE||(alignment&(alignment-1U)))return EINVAL;
	start=round_down(paddr,PAGE_SIZE);
	last=round_down(paddr+size-1,PAGE_SIZE);
	if(last<start||last-start>SIZE_MAX-PAGE_SIZE)return EOVERFLOW;
	mapped_size=(size_t)(last-start)+PAGE_SIZE;
	offset=paddr-start;
	alignment_offset=start&((uint64_t)alignment-1U);
	if(dma_is_coherent(dev))prot|=IOMMU_CACHE;
	if((r=iommu_device_domain_pin(dev,&domain,&pin)))return r;
	dma_iommu_test_notify(dev,DMA_IOMMU_TEST_DOMAIN_PINNED);
	dma_iommu_test_notify(dev,DMA_IOMMU_TEST_MAP_STARTED);
	if((r=iommu_mapping_guard_lock(pin))){
		iommu_domain_pin_put(pin);
		return r;
	}
	identity=start>=domain->aperture_start&&start<=limit&&
		mapped_size-1U<=limit-start&&
		last<=domain->aperture_end&&PAGE_SIZE-1U<=domain->aperture_end-last;
	minimum=PAGE_SIZE;
	if(identity)iova=start;
	else if((r=dma_iommu_find_aligned_iova(domain,pin,minimum,limit,mapped_size,
			alignment,alignment_offset,&iova)))
		goto out;
	for(;;){
		r=dma_iommu_map_batch(dev,domain,pin,iova,start,mapped_size,prot,caller,
				      &batched,&reserved);
		if(r){
			if(!identity&&(r==EBUSY||r==EEXIST)){
				if(iova>UINT64_MAX-mapped_size){r=ENOSPC;break;}
				minimum=iova+mapped_size;
				if((r=dma_iommu_find_aligned_iova(domain,pin,minimum,limit,mapped_size,
					alignment,alignment_offset,&iova)))break;
				if(iova>UINT64_MAX-offset){r=EOVERFLOW;break;}
				continue;
			}
			break;
		}
		if(reserved){
			if(iova!=start){
				if(iova>UINT64_MAX-mapped_size){r=ENOSPC;break;}
				minimum=iova+mapped_size;
			}
			identity=false;
			if((r=dma_iommu_find_aligned_iova(domain,pin,minimum,limit,mapped_size,
				alignment,alignment_offset,&iova)))break;
			if(iova>UINT64_MAX-offset){r=EOVERFLOW;break;}
			continue;
		}
		if(batched){
			*dma=iova+offset;
			r=0;
			break;
		}
		r=dma_iommu_map_pages(dev,domain,pin,iova,start,mapped_size,prot);
		if(!r){
			*dma=iova+offset;
			break;
		}
		if(!identity&&(r==EBUSY||r==EEXIST)){
			if(iova>UINT64_MAX-mapped_size){r=ENOSPC;break;}
			minimum=iova+mapped_size;
			if((r=dma_iommu_find_aligned_iova(domain,pin,minimum,limit,mapped_size,
				alignment,alignment_offset,&iova)))break;
			if(iova>UINT64_MAX-offset){r=EOVERFLOW;break;}
			continue;
		}
		break;
	}
out:
	iommu_mapping_guard_unlock(pin);
	iommu_domain_pin_put(pin);
	return r;
}

#ifdef CONFIG_SELFTEST
int dma_iommu_map_test_range(device*dev,uint64_t paddr,size_t size,uint64_t limit,
	size_t alignment,const char*caller,dma_addr_t*dma){
	return dma_iommu_map_range(dev,paddr,size,limit,alignment,caller,dma);
}
#endif

/* One page that would not go retains the whole range. */
dma_unmap_state dma_iommu_unmap_range(device*dev,uint64_t iova,size_t size){
	uint64_t start,last;
	size_t mapped_size;
	dma_unmap_state state;
	if(!iommu_device_is_attached(dev)||iommu_device_dma_direct(dev)||!size||
		iova>UINT64_MAX-(size-1))return DMA_UNMAP_NONE;
	start=round_down(iova,PAGE_SIZE);
	last=round_down(iova+size-1,PAGE_SIZE);
	mapped_size=(size_t)(last-start)+PAGE_SIZE;
	state=dma_iommu_unmap_batch(dev,start,mapped_size);
	if(state!=DMA_UNMAP_NONE)return state;
	for(iova=start;;iova+=PAGE_SIZE){
		dma_unmap_state page=dma_iommu_unmap_page(dev,iova);
		if(page>state)state=page;
		if(iova==last||iova>UINT64_MAX-PAGE_SIZE)break;
	}
	return state;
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

/* Tries of one translated map before a range that keeps being taken fails it. */
#define DMA_IOMMU_MAP_TRIES 16U

#ifdef CONFIG_FULL_SELFTEST
/* Selftests take or refuse the range here, between the claim and the map. */
void dma_iommu_test_set_map_hook(int(*hook)(device*dev,uint64_t iova,size_t size)){
	__atomic_store_n(&dma_iommu_map_test_hook,hook,__ATOMIC_RELEASE);
	log_debug("DMA IOMMU selftest map hook %s",hook?"installed":"cleared");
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
	const iommu_domain*domain;
	iommu_domain_pin*domain_pin;
	uint64_t start=round_down(paddr,PAGE_SIZE);
	uint64_t last,offset,minimum=PAGE_SIZE,iova=0;
	size_t mapped_size;
	unsigned prot=IOMMU_READ|IOMMU_WRITE|IOMMU_NOEXEC;
	bool used,reserved;
	int r;
	if(!dma)return EINVAL;
	*dma=UINT64_MAX;
	if(!size||paddr>UINT64_MAX-(size-1))return EOVERFLOW;
	start=round_down(paddr,PAGE_SIZE);
	last=round_down(paddr+size-1,PAGE_SIZE);
	mapped_size=(size_t)(last-start)+PAGE_SIZE;
	offset=paddr-start;
	if((r=iommu_device_domain_pin(dev,&domain,&domain_pin))!=0)
		return r==ENODEV?ENOTSUP:r;
	if((r=iommu_mapping_guard_lock(domain_pin))){
		iommu_domain_pin_put(domain_pin);
		return r;
	}
	if(dma_is_coherent(dev))prot|=IOMMU_CACHE;
	for(unsigned tries=0;tries<DMA_IOMMU_MAP_TRIES;tries++){
		r=iommu_find_iova_pinned(domain,domain_pin,minimum,
			dma_streaming_mask(dev),mapped_size,&iova);
		if(r)break;
		r=dma_iommu_map_batch(dev,domain,domain_pin,iova,start,mapped_size,
				      prot,__func__,&used,&reserved);
		if(!r&&used){
			*dma=iova+offset;
			iommu_mapping_guard_unlock(domain_pin);
			iommu_domain_pin_put(domain_pin);
			return 0;
		}
		/* A reserved or already claimed DMA range is skipped before retrying. */
		if(r==EBUSY||r==EEXIST){
			uint64_t again=iova;
			if(!iommu_find_iova_pinned(domain,domain_pin,iova,
				dma_streaming_mask(dev),mapped_size,&again)&&
				again!=iova){
				minimum=again;
				minimum=again;
				continue;
			}
			break;
		}
		if(!r&&(!used||reserved)){
			r=EBUSY;
			if(!dma_iommu_search_past(iova,mapped_size,&minimum)){
				r=ENOSPC;
				break;
			}
			continue;
		}
		break;
	}
	if(r){
		if(!__atomic_exchange_n(&warned,true,__ATOMIC_RELAXED))
			log_warn("translated DMA map for %s failed: %s",dev->id,strerror(r));
		iommu_mapping_guard_unlock(domain_pin);
		iommu_domain_pin_put(domain_pin);
		return r;
	}
	r=EBUSY;
	iommu_mapping_guard_unlock(domain_pin);
	iommu_domain_pin_put(domain_pin);
	return r;
}

#ifdef CONFIG_SELFTEST
int dma_iommu_test_map_translated(device*dev,uint64_t paddr,size_t size,dma_addr_t*dma){
	return dma_iommu_map_translated(dev,paddr,size,dma);
}
#endif

static int dma_coherent_unmap_checked(dma_coherent_mapping *mapping)
{
	dma_iommu_page *page;
	uint64_t address;
	uintn_t flags;
	int r = 0;

	if (mapping->pages)
		return dma_noncontiguous_unmap(mapping);
	if (mapping->translated != (iommu_device_is_attached(mapping->dev) &&
				     !iommu_device_dma_direct(mapping->dev)))
		return EBUSY;
	if (!mapping->translated)
		return 0;

	while (mapping->unmapped < mapping->size) {
		address = mapping->dma + mapping->unmapped;
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		page = dma_iommu_find_locked(mapping->dev, address);
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (!page && mapping->failed_alloc) {
			/* The failed allocation may have stopped at this page. */
		} else if (!page ||
			   dma_iommu_unmap_page(mapping->dev, address) != DMA_UNMAP_DONE) {
			r = EIO;
			break;
		}
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		mapping->unmapped += PAGE_SIZE;
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	}
	return r;
}

/*
 * Any one of equal aliases will do, as long as no other unmap has it.  An
 * address inside a mapping that names no alias belongs to it all the same.
 */
static dma_coherent_alias *dma_coherent_alias_find(device *dev, dma_addr_t dma, size_t size,
						   dma_direction direction,
						   dma_coherent_mapping **mapping,
						   bool *owned)
{
	uint64_t last;

	*owned = false;
	if (!size)
		return NULL;
	last = dma_range_last(dma, size);
	for (dma_range *range = dma_range_first(&coherent_dma, dev, dma, last); range;
	     range = dma_range_next(range, dma, last)) {
		dma_coherent_alias *alias = range->item;

		if (!alias) {
			*owned = true;
			continue;
		}
		if (alias->dma != dma || alias->size != size || alias->direction != direction)
			continue;
		*owned = true;
		if (alias->busy)
			continue;
		*mapping = range->owner;
		return alias;
	}
	return NULL;
}

static dma_unmap_state dma_coherent_alias_unmap(device *dev, dma_addr_t dma, size_t size,
						dma_direction direction)
{
	dma_coherent_mapping *mapping = NULL;
	dma_coherent_alias *alias;
	dma_iommu_page *page;
	uint64_t start;
	size_t span;
	uintn_t flags;
	bool owned;
	int r = 0;

	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	alias = dma_coherent_alias_find(dev, dma, size, direction, &mapping, &owned);
	if (!alias) {
		spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
		return owned ? DMA_UNMAP_RETAINED : DMA_UNMAP_NONE;
	}
	alias->busy = true;
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	dma_iommu_test_notify(dev, DMA_IOMMU_TEST_ALIAS_CLAIMED);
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
		page = dma_iommu_find_locked(dev, start + alias->unmapped);
		if (!page || !page->mapping || page->refs < 2 ||
		    page->mapping->refs < 2)
			r = EIO;
		else if (page->changing || page->mapping->changing)
			r = EBUSY;
		else {
			page->refs--;
			page->mapping->refs--;
		}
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
		return DMA_UNMAP_RETAINED;
	}
	dma_coherent_alias_drop(mapping, alias);
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	free(alias);
	return DMA_UNMAP_DONE;
}

#ifdef CONFIG_FULL_SELFTEST
/* Asks the mapping list what the trees are asked; a bit names each difference. */
unsigned int dma_coherent_test_compare(device *dev, void *cpu, uint64_t physical,
				       dma_addr_t dma, size_t size, dma_direction direction)
{
	bool valid = physical != UINT64_MAX;
	bool allocated = false, by_dma = false, by_cpu = false, synced = false;
	bool owned = false, unclaimed = false, tree_owned;
	bool tree_allocated = dma_is_coherent_allocation(dev, dma, size);
	bool tree_by_dma = dma_coherent_dma_range(dev, dma, size);
	bool tree_by_cpu = dma_coherent_cpu_range(dev, cpu, size);
	bool tree_synced = !dma_sync_coherent(dev, cpu, dma, size);
	dma_coherent_mapping *found = NULL, *tree_found, *owner = NULL;
	dma_coherent_alias *alias;
	int overlap = 0, tree_overlap;
	unsigned int differences = 0;
	uintn_t flags = spinlock_lock_irqsave(&dma_coherent_lock);

	for (dma_coherent_mapping *m = dma_coherent_mappings; m; m = m->next) {
		bool at_dma = range_contains(m->dma, m->size, dma, size);

		for (alias = m->aliases; alias; alias = alias->next) {
			if (range_contains(alias->dma, alias->size, dma, size))
				at_dma = true;
			if (m->dev == dev && alias->dma == dma && alias->size == size &&
			    alias->direction == direction) {
				owned = true;
				unclaimed |= !alias->busy;
			}
		}
		if (m->dev == dev) {
			owned |= dma_ranges_overlap(dma, size, m->dma, m->size);
			allocated |= at_dma;
			by_dma |= at_dma && m->cpu_coherent;
			if (m->cpu_coherent && range_contains((uintptr_t)m->cpu, m->size,
							      (uintptr_t)cpu, size)) {
				by_cpu = true;
				synced |= at_dma;
			}
		}
		if (!overlap &&
		    (dma_ranges_overlap((uintptr_t)cpu, size, (uintptr_t)m->cpu, m->size) ||
		     dma_backing_overlap(m, cpu, physical, valid, size)))
			overlap = dma_coherent_claim(m, dev, &found);
	}
	if (!overlap && found)
		overlap = dma_coherent_holds(found, cpu, physical, valid, size);
	tree_overlap = dma_coherent_find_overlap(dev, cpu, physical, valid, size, &tree_found);
	alias = dma_coherent_alias_find(dev, dma, size, direction, &owner, &tree_owned);
	if (allocated != tree_allocated)
		differences |= BIT(0);
	if (by_dma != tree_by_dma)
		differences |= BIT(1);
	if (by_cpu != tree_by_cpu)
		differences |= BIT(2);
	if (synced != tree_synced)
		differences |= BIT(3);
	if (overlap != tree_overlap || (!overlap && found != tree_found))
		differences |= BIT(4);
	if (owned != tree_owned || unclaimed != !!alias ||
	    (alias && (alias->dma != dma || alias->size != size ||
		       alias->direction != direction || owner->dev != dev)))
		differences |= BIT(5);
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	return differences;
}
#endif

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
	bool coherent=false,cacheable;
	if(unlikely(!dev||(tree=device_get_fdt_locked(dev))==NULL))return false;
	cacheable=dev->status==DEVICE_STARTED||dev->status==DEVICE_PROBING;
	if(cacheable&&__atomic_load_n(&dev->dma_coherent_valid,__ATOMIC_ACQUIRE))
		return dev->dma_coherent_cached;
	node=dev->of.node;
	while(node>=0){
		if(fdt_getprop(tree,node,"dma-coherent",&len)){
			coherent=true;
			break;
		}
		node=fdt_parent_offset(tree,node);
	}
	if(cacheable){
		dev->dma_coherent_cached=coherent;
		__atomic_store_n(&dev->dma_coherent_valid,true,__ATOMIC_RELEASE);
	}
	return coherent;
}

void dma_for_device(device*dev,void*cpu,size_t size,dma_direction dir){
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

void dma_for_cpu(device*dev,void*cpu,size_t size,dma_direction dir){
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
	uint64_t mask;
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
		return dma_alloc_noncontiguous_aligned(dev, size, dma, 0, alignment, true);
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
	mapping->physical = physical;
	mapping->dma = physical;
	mapping->size = mapped_size;
	mapping->uncached = uncached && alias;
	mapping->cpu_coherent = coherent || mapping->uncached;
	mapping->translated = iommu_device_is_attached(dev) && !iommu_device_dma_direct(dev);
	mapping->busy = true;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	dma_coherent_link(mapping);
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	r = dma_iommu_map_range(dev, physical, size, mask, alignment, __func__,
				 &mapping->dma);
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	if (mapping->closing && !r)
		r = EBUSY;
	mapping->failed_alloc = r != 0;
	mapping->closing |= r != 0;
	if (!r) {
		mapping->busy = false;
		dma_coherent_publish(mapping);
	}
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	if (r) {
		(void)dma_coherent_retire(mapping);
		return NULL;
	}
	*dma = mapping->dma;
	mem_barrier();
	return cpu;

alloc_iova:
	mm_mem_free(backing);
	free(mapping);
	return dma_alloc_noncontiguous_aligned(dev, size, dma, 0, alignment, true);
fail_backing:
	mm_mem_free(backing);
fail_mapping:
	free(mapping);
	return NULL;
}

void dma_iommu_unreserve(dma_iommu_batch *batch)
{
	uintn_t flags;

	if (!batch)
		return;
	flags = spinlock_lock_irqsave(&dma_iommu_lock);
	dma_iova_unlink(&batch->pages[0]);
	spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
	dma_iommu_test_notify(batch->pages[0].dev, DMA_IOMMU_TEST_RESERVATION_UNLINKED);
	if (batch->domain_pin) {
		iommu_domain_pin_put(batch->domain_pin);
		batch->domain_pin = NULL;
	}
	free(batch);
}

static void dma_noncontiguous_unreserve(dma_coherent_mapping *mapping)
{
	dma_iommu_batch *batch = mapping->batch;

	mapping->batch = NULL;
	dma_iommu_unreserve(batch);
}

int dma_iommu_reserve(device *dev, uint64_t limit, size_t size,
		      uint64_t alignment, uint64_t offset, uint64_t required,
		      dma_iommu_batch **out, uint64_t *address)
{
	dma_iommu_batch *batch;
	const iommu_domain *domain;
	uint64_t minimum = PAGE_SIZE, iova, next;
	uintn_t flags;
	iommu_domain_pin *domain_pin;
	int r;

	if (!size || size % PAGE_SIZE || alignment < PAGE_SIZE ||
	    (alignment & (alignment - 1)) || offset >= alignment || offset % PAGE_SIZE ||
	    required < PAGE_SIZE || required > alignment || (required & (required - 1)))
		return EINVAL;
	if ((r = iommu_device_domain_pin(dev, &domain, &domain_pin)) != 0)
		return r == ENODEV ? ENOTSUP : r;
	batch = zalloc(sizeof(*batch) + sizeof(batch->pages[0]));
	if (!batch) {
		iommu_domain_pin_put(domain_pin);
		return ENOMEM;
	}
	batch->domain_pin = domain_pin;
	for (;;) {
		iova = round_down(minimum, alignment);
		if (iova > UINT64_MAX - offset) {
			r = ENOSPC;
			goto retry_space;
		}
		iova += offset;
		if (iova < minimum) {
			if (iova > UINT64_MAX - alignment) {
				r = ENOSPC;
				goto retry_space;
			}
			iova += alignment;
		}
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		r = dma_iova_find_free(domain, iova, size, &next);
		spinlock_unlock_irqrestore(&dma_iommu_lock, flags);
		if (r)
			goto retry_space;
		if (next != iova) {
			minimum = next;
			continue;
		}
		r = iommu_find_iova_pinned(domain, domain_pin, iova, limit, size, &iova);
		if (r)
			goto retry_space;
		if ((iova & (alignment - 1)) != offset) {
			minimum = iova;
			continue;
		}
		flags = spinlock_lock_irqsave(&dma_iommu_lock);
		r = dma_iova_find_free(domain, iova, size, &next);
		if (!r && next == iova)
			r = iommu_reserved_iova_next_pinned(domain, domain_pin, iova, size, &next);
		if (!r && next == iova) {
			batch->iova = iova;
			batch->size = size;
			batch->live = 1;
			batch->pages[0] = (dma_iommu_page) {
				.dev = dev, .domain = domain, .iova = iova, .size = size,
				.refs = 1, .reserved = true, .batch = batch,
			};
			dma_iova_link(&batch->pages[0]);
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
		iommu_domain_pin_put(domain_pin);
		free(batch);
		return r;
	}
	*out = batch;
	*address = iova;
	return 0;
}

void dma_noncontiguous_reserve_policy(size_t required, uint64_t physical_color,
	bool preserve_order, uint64_t *alignment, uint64_t *offset)
{
	*alignment = required;
	*offset = 0;
	if (!preserve_order)
		return;
	*alignment = MAX(BIT(21), required);
	*offset = physical_color & (*alignment - 1);
	if (*offset & (required - 1)) {
		*alignment = required;
		*offset = 0;
	}
}

static int dma_noncontiguous_reserve(dma_coherent_mapping *mapping, size_t required,
				     bool preserve_order)
{
	dma_iommu_batch *batch;
	uint64_t address, alignment, offset;
	uintn_t flags;
	int r;

	dma_noncontiguous_reserve_policy(required, page_to_phys(mapping->pages[0]),
		preserve_order, &alignment, &offset);
	r = dma_iommu_reserve(mapping->dev, dma_coherent_mask(mapping->dev),
			      mapping->size, alignment, offset, required, &batch, &address);
	if (r)
		return r;
	mapping->domain = batch->pages[0].domain;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	mapping->dma = address;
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
					   unsigned int attrs, size_t alignment,
						   bool preserve_order)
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
	dma_coherent_link(mapping);
	spinlock_unlock_irqrestore(&dma_coherent_lock, flags);
	r = dma_noncontiguous_reserve(mapping, alignment, preserve_order);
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
	if (!r) {
		mapping->busy = false;
		dma_coherent_publish(mapping);
	}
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
	return dma_alloc_noncontiguous_aligned(dev, size, dma, attrs, PAGE_SIZE, false);
}

void *dma_alloc_noncontiguous(device *dev, size_t size, dma_addr_t *dma)
{
	return dma_alloc_noncontiguous_attrs(dev, size, dma, 0);
}

static int dma_coherent_retire(dma_coherent_mapping *mapping)
{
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
	dma_coherent_unlink(mapping);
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
	dma_coherent_mapping *mapping = NULL;
	uintn_t flags;

	(void)size;
	if (!cpu)
		return 0;
	flags = spinlock_lock_irqsave(&dma_coherent_lock);
	for (dma_range *range = dma_coherent_buffer_first(cpu); range;
	     range = dma_coherent_buffer_next(range, cpu)) {
		dma_coherent_mapping *m = range->owner;

		if (m->dev == dev && m->cpu == cpu && m->dma == dma) {
			mapping = m;
			break;
		}
	}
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
	else
		dma_coherent_alias_link(mapping, alias);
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

static int dma_contiguous_range(device *dev, void *cpu, uintn_t physical, size_t size)
{
	uintn_t address = (uintn_t)cpu;
	size_t offset = PAGE_SIZE - (physical & (PAGE_SIZE - 1U));

	if (size - 1U > UINTN_MAX - address)
		return EOVERFLOW;
	if (address == mm_phys_to_virt(physical))
		return 0;
	while (offset < size) {
		uintn_t at = mm_virt_to_phys(address + offset);

		if (at != physical + offset) {
			log_error("noncontiguous DMA dev=%s VA=%p first_PA=%#llx offset=%zu next_PA=%#llx",
				dev ? dev->id : "none", cpu, (unsigned long long)physical,
				offset, (unsigned long long)at);
			return at == UINTN_MAX ? EFAULT : EINVAL;
		}
		if (size - offset <= PAGE_SIZE)
			break;
		offset += PAGE_SIZE;
	}
	return 0;
}

/* cpu_bounce: the bounce page cpu is, gone when a failed map has taken it over. */
static dma_addr_t dma_map_single_internal(device *dev, void *cpu, size_t size, dma_direction dir,
					  dma_bounce **cpu_bounce)
{
	dma_coherent_mapping *cpu_pin, *physical_pin;
	dma_coherent_alias *alias = NULL;
	uint64_t mask = dma_streaming_mask(dev);
	uintn_t phys, flags;
	dma_addr_t address;
	const char*reason="physical coherent alias";
	bool translated;
	int r;

	if (dev && __atomic_load_n(&dev->dma_stopped, __ATOMIC_ACQUIRE)) {
		return dma_map_rejected(dev,cpu,size,dir,"stopped",ESHUTDOWN);
	}
	if (!cpu || !size || (unsigned)dir > DMA_BIDIRECTIONAL) {
		return dma_map_rejected(dev,cpu,size,dir,"buffer/length/direction",EINVAL);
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
	translated = iommu_device_is_attached(dev) && !iommu_device_dma_direct(dev);
	if (!cpu_pin && unlikely(dma_bounce_needed(cpu, size))) {
		dma_bounce *bounce = dma_bounce_new(dev, cpu, size, translated ? UINT64_MAX : mask);

		if (!bounce)
			return dma_map_rejected(dev, cpu, size, dir, "bounce page", ENOMEM);
		address = dma_map_single_internal(dev, dma_bounce_copy(bounce), size, dir, &bounce);
		if (address != UINT64_MAX)
			dma_bounce_add(bounce, address);
		else if (bounce)
			dma_bounce_free(bounce);
		return address;
	}
	phys = mm_virt_to_phys((uintn_t)cpu);
	if (phys == UINTN_MAX || size - 1U > UINTN_MAX - phys ||
	    (!translated && (phys > mask || size - 1U > mask - phys))) {
		dma_coherent_map_end(cpu_pin);
		return dma_map_rejected(dev,cpu,size,dir,"physical address/mask",
			phys==UINTN_MAX?EFAULT:EOVERFLOW);
	}
	address = phys;
	r = dma_contiguous_range(dev, cpu, phys, size);
	if (r)
		goto out;
	r = dma_coherent_map_begin(dev, cpu, phys, true, size, &physical_pin);
	if (r)
		goto out;
	if (translated && !physical_pin) {
		dma_addr_t address = dma_stream_map(dev, cpu, phys, size, dir, cpu_bounce);
		int error = errno;

		dma_coherent_map_end(cpu_pin);
		if (address == UINT64_MAX)
			return dma_map_rejected(dev,cpu,size,dir,"streaming IOVA",error);
		return address;
	}
	if (phys > mask || size - 1U > mask - phys) {
		r = EOVERFLOW;
		goto physical_out;
	}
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
		r = dma_iommu_map_range(dev, phys, size, mask, PAGE_SIZE,
					__func__, &address);
	if (!r && alias)
		alias->dma = address;
	if (!r && alias) {
		flags = spinlock_lock_irqsave(&dma_coherent_lock);
		dma_coherent_alias_link(physical_pin, alias);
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

static void dma_trace_map(device *dev, void *cpu, size_t size, dma_addr_t address, int error)
{
	static unsigned anonymous;
	unsigned *counter = dev ? &dev->dma_map_traces : &anonymous;
	unsigned count = __atomic_load_n(counter, __ATOMIC_RELAXED);
	uint64_t first = 0, last = UINT64_MAX, mask, physical;
	int window_error;

	if (!error) {
		for (;;) {
			if (count >= 8)
				return;
			if (__atomic_compare_exchange_n(counter, &count, count + 1, false,
						__ATOMIC_RELAXED, __ATOMIC_RELAXED))
				break;
		}
	}
	mask = dma_streaming_mask(dev);
	physical = cpu ? mm_virt_to_phys((uintn_t)cpu) : UINTN_MAX;
	window_error = iommu_device_aperture(dev, &first, &last);
	if (window_error)
		first = 0, last = mask;
	log_debug("stream map dev=%s PA=%#llx IOVA=%#llx size=%zu aperture=%#llx-%#llx mask=%#llx window_errno=%d errno=%d",
		 dev ? dev->id : "none", (unsigned long long)physical,
		 (unsigned long long)address, size, (unsigned long long)first,
		 (unsigned long long)last, (unsigned long long)mask, window_error, error);
}

dma_addr_t dma_map_single(device *dev, void *cpu, size_t size, dma_direction dir)
{
	dma_addr_t address = dma_map_single_internal(dev, cpu, size, dir, NULL);

	if (dma_map_trace) {
		int saved = errno;

		dma_trace_map(dev, cpu, size, address, address == UINT64_MAX ? saved : 0);
		SETERR(saved);
	}
	return address;
}

static void dma_sync_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir);

void dma_unmap_single(device *dev, dma_addr_t dma, size_t size, dma_direction dir)
{
	/* Off the list before the address can be given out again. One that stays
	 * mapped keeps its address, and its mapping keeps the bounce page. */
	dma_bounce *bounce = dma_bounce_take(dev, dma);
	dma_unmap_state state = dma_stream_unmap(dev, dma, size, dir, bounce);

	if (state != DMA_UNMAP_NONE)
		return;
	state = dma_coherent_alias_unmap(dev, dma, size, dir);
	if (state == DMA_UNMAP_NONE) {
		dma_sync_for_cpu(dev, dma, size, dir);
		state = dma_iommu_unmap_range(dev, dma, size);
	}
	if (likely(!bounce))
		return;
	if (state != DMA_UNMAP_RETAINED)
		dma_bounce_finish(bounce, dir);
	else /* No mapping record to hold it: the page is never given back. */
		dma_bounce_copy_back(bounce, dir);
}

void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	dma_sync_for_cpu(dev,dma,size,dir);
	dma_bounce_sync(dev,dma,size,dir,true);
}

static void dma_sync_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(dma_stream_sync(dev,dma,size,dir,true))return;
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
	dma_bounce_sync(dev,dma,size,dir,false);
	if(dma_stream_sync(dev,dma,size,dir,false))return;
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
