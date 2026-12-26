/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel heap
 *
 * This is the public mm_mem_* API. It routes a request to one of three
 * backends depending on when it is made and how big it is:
 *
 *   - before the page allocator exists, to the early boot pool
 *   - objects up to a couple of KiB, to the slab caches
 *   - anything larger, or with an alignment a slab cannot give, to whole
 *     pages from the buddy allocator
 *
 * A pointer is always freed by the backend that produced it, decided by
 * address range and by the struct page behind it, so callers never have to
 * know which one they got.
 *
 */

#define TAG "mm-heap"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<readable.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/unusable.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/page.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/fault.h>
#include<kernel/soc/cpu.h>
#include<platform.h>

static size_t heap_size=0;

bool mm_heap_is_initialized(void){
	return mm_early_is_ready();
}

void mm_heap_init(void){
	if(unlikely(mm_early_is_ready()))return;
	mm_early_init();
	heap_size+=mm_early_total();
}

// turn one MEM_AVAILABLE bank into mapped, allocatable pages
static size_t add_heap(memory_map*item){
	if(!item->flags.bits.readable||!item->flags.bits.writable)return 0;
	uintn_t base=round_up(item->base,PAGE_SIZE),off=base-item->base;
	// off is trimmed off the front of the region, so it shrinks the length
	size_t len=round_down(item->size-off,PAGE_SIZE);
	/*
	 * ARM32 keeps the allocator's page_to_virt() contract through the
	 * linear map.  Physical RAM above that window may still be described by
	 * the firmware, but it cannot be handed to the buddy allocator without a
	 * highmem mapping path.
	 */
	if(base>=VIRT_MEMORY_SIZE)return 0;
	if((uint64_t)base+len>VIRT_MEMORY_SIZE)
		len=round_down(VIRT_MEMORY_SIZE-base,PAGE_SIZE);
	if(len<=0)return 0;
	/*
	 * A kexec handover's unusable pages are never mapped nor given out:
	 * memory lent to another VM faults even on a speculative fill. The
	 * bank stays one physical map entry; without a handover it is one run.
	 */
	size_t added=0,mapped=0;
	uintn_t at=base,end=base+len;
	size_t run;
	for(;(run=mm_usable_next(&at,end));at+=run){
		/* as for a whole bank: one run that cannot be mapped keeps the bank out */
		if(!mm_map_kernel_phy_block(at,run,item->type,item->flags)){
			log_error("remap available memory 0x%"FMT_HN" failed: %s",at,strerr);
			return 0;
		}
		mapped++;
	}
	if(!mapped)return 0;
	int registered=mm_add_phy_mem_simple(item->name,MEM_HEAP,base,len,item->flags.num);
	if(unlikely(registered)){
		log_warn("register memory bank 0x%"FMT_HN" failed: %s",base,strerror(registered));
		return 0;
	}
	for(at=base;(run=mm_usable_next(&at,end));at+=run){
		mm_page_add_range(at,run);
		added+=run;
	}
	heap_size+=added;
	return added;
}

void mm_mem_init(void){
	char buff[64];
	size_t size=0,add,i,ret;
	memory_map item;
	/*
	 * Firmware topology is immutable after this point. It is built before
	 * descriptors and free lists so admission never relabels RAM.
	 */
	numa_early_init();
	// mem_map has to exist before any page can be handed to the allocator
	mm_page_init();
	do{
		add=0;
		/*
		 * The index has to advance: a bank that cannot be turned into
		 * heap (read only, or a failed remap) stays MEM_AVAILABLE, and
		 * refetching index 0 forever used to hang the kernel here with
		 * no log and no panic. The outer loop rescans from zero, so
		 * entries whose index shifted are still picked up.
		 */
		for(i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++)
			if((ret=add_heap(&item))>0)add+=ret;
		size+=add;
	}while(add>0);
	PANIC_IF(size<MIN_MEMORY,"Memory too small to run kernel");
	mm_slab_init();
	log_info("initialized %"FMT_S" bytes (%s) memory",size,readable_float(buff,size));
}

/*
 * An alignment the slab cannot promise has to be served by whole pages,
 * because a buddy block of order N is always 2^N pages aligned. Slab objects
 * are only aligned to their size class.
 */
#define SLAB_GUARANTEED_ALIGN 16

#ifdef CONFIG_MM_SELFTEST
/* The task that finds no two free pages side by side, as in fragmented memory. */
static task*mm_test_no_runs;

void mm_test_set_no_runs(task*t){
	__atomic_store_n(&mm_test_no_runs,t,__ATOMIC_RELEASE);
}

static bool mm_test_no_run(size_t size){
	task*t=__atomic_load_n(&mm_test_no_runs,__ATOMIC_ACQUIRE);
	return size>PAGE_SIZE&&unlikely(t)&&t==task_current();
}
#endif

void*mm_mem_alloc(size_t size){
	if(unlikely(size==0))EPRET(EINVAL);
#if WORD_SIZE==8
	if(unlikely(size>=BITMASK(48)))EPRET(ENOMEM);
#endif
#ifdef CONFIG_MM_SELFTEST
	if(mm_test_no_run(size))EPRET(ENOMEM);
#endif
	if(likely(mm_slab_is_ready()))return mm_slab_alloc(size);
	// still booting, the page allocator does not exist yet
	return mm_early_alloc(size,SLAB_GUARANTEED_ALIGN);
}

void*mm_mem_alloc_align(size_t align,size_t size){
	unsigned order;
	size_t pages;
	page*p;
	if(unlikely(align==0||size==0))EPRET(EINVAL);
	// round_up() and the buddy order arithmetic both need a power of two
	if(unlikely((align&(align-1))!=0))EPRET(EINVAL);
#if WORD_SIZE==8
	if(unlikely(size>=BITMASK(48)))EPRET(ENOMEM);
#endif
	if(unlikely(!mm_slab_is_ready()))return mm_early_alloc(size,align);
#ifdef CONFIG_MM_SELFTEST
	if(mm_test_no_run(size))EPRET(ENOMEM);
#endif
	if(align<=SLAB_GUARANTEED_ALIGN)return mm_slab_alloc(size);
	/*
	 * Ask for a block big enough that its natural buddy alignment already
	 * satisfies the request, which is why no padding is needed.
	 */
	pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	if(align>PAGE_SIZE)pages=MAX(pages,align/PAGE_SIZE);
	for(order=0;(UL(1)<<order)<pages;order++);
	if(unlikely(order>=MAX_ORDER))EPRET(ENOMEM);
	if(unlikely(!(p=alloc_pages(order))))EPRET(ENOMEM);
	return page_to_virt(p);
}

void*mm_mem_alloc_align_below(size_t align,size_t size,uintn_t max_phys){
	unsigned order;
	size_t pages;
	page*p;
	if(unlikely(align==0||size==0))EPRET(EINVAL);
	if(unlikely((align&(align-1))!=0))EPRET(EINVAL);
#if WORD_SIZE==8
	if(unlikely(size>=BITMASK(48)))EPRET(ENOMEM);
#endif
	if(max_phys==UINTN_MAX)return mm_mem_alloc_align(align,size);
	if(unlikely(!mm_slab_is_ready()))EPRET(ENOTSUP);
	pages=round_up(size,PAGE_SIZE)/PAGE_SIZE;
	if(align>PAGE_SIZE)pages=MAX(pages,align/PAGE_SIZE);
	for(order=0;(UL(1)<<order)<pages;order++);
	if(unlikely(order>=MAX_ORDER))EPRET(ENOMEM);
	if(unlikely(!(p=alloc_pages_below(order,max_phys))))return NULL;
	return page_to_virt(p);
}

void mm_mem_free(void*buffer){
	// ISO C requires free(NULL) to be a no-op and cleanup paths rely on it
	if(unlikely(!buffer))return;
	// an early allocation is always freed back to the early pool
	if(mm_early_owns(buffer)){
		mm_early_free(buffer);
		return;
	}
	mm_slab_free(buffer);
}

// usable bytes behind a pointer, whichever backend produced it
static size_t alloc_size_of(void*buffer){
	if(mm_early_owns(buffer))return mm_early_size_of(buffer);
	return mm_slab_size(buffer);
}

void*mm_mem_realloc(void*buffer,size_t size){
	void*ret;
	size_t old;
	if(unlikely(!buffer))return mm_mem_alloc(size);
	if(unlikely(size==0)){
		mm_mem_free(buffer);
		return NULL;
	}
	old=alloc_size_of(buffer);
	/*
	 * A pointer neither backend recognises has no knowable length, so
	 * copying from it would read past whatever it really is. A vmalloc
	 * pointer lands here, and its guard page makes that fatal.
	 */
	if(unlikely(old==0))EPRET(EINVAL);
	// already big enough, and not so oversized that it is worth shrinking
	if(old>=size&&old<=size*2)return buffer;
	if(unlikely(!(ret=mm_mem_alloc(size))))return NULL;
	memcpy(ret,buffer,MIN(old,size));
	mm_mem_free(buffer);
	return ret;
}

void*mm_mem_alloc_pages(size_t pages){
	return mm_mem_alloc_align(PAGE_SIZE,pages*PAGE_SIZE);
}

#if defined(CONFIG_MM_SELFTEST)&&defined(ARCH_VMAP_SHARED)
/* What kvmalloc() gives is always of single pages, so a free() of it shows. */
static bool kv_test_pages;
REGISTER_EARLY_CMDLINE(kv_pages_test){
	.key="kv_pages_test",
	.type=cmd_cb_bool,
	.target.ptr=&kv_test_pages,
	.val_len=sizeof(kv_test_pages),
};
#endif

/*
 * A kexec can leave no run longer than a few pages. Without one the pages are
 * taken one by one and mapped side by side, which a device does not see. Only
 * where every process sees what is mapped there.
 */
void*kvmalloc(size_t size){
#ifdef ARCH_VMAP_SHARED
	if(size>PAGE_SIZE&&likely(mm_slab_is_ready())){
#ifdef CONFIG_MM_SELFTEST
		if(kv_test_pages||mm_test_no_run(size))return vzalloc(size);
#endif
		void*p=mm_slab_alloc_flags(size,0);
		return likely(p)?p:vzalloc(size);
	}
#endif
	return mm_mem_alloc(size);
}

void*kvzalloc(size_t size){
	void*p=kvmalloc(size);
	if(p)memzero(p,size);
	return p;
}

// always moves; old_size is what to keep of it
void*kvrealloc(void*buffer,size_t old_size,size_t size){
	void*p=kvmalloc(size);
	if(!p)return NULL;
	if(buffer)memcpy(p,buffer,MIN(old_size,size));
	kvfree(buffer);
	return p;
}

void kvfree(void*buffer){
	uintn_t at=(uintn_t)buffer;
	if(at>=VIRT_VMALLOC_START&&at<VIRT_VMALLOC_END){
		cpu*c=cpu_get_current();
		/* The interrupt may have stopped who holds the lock this takes. */
		WARN_WITH(c&&c->irq_frame,"unmapping %p in an interrupt",buffer);
		vfree(buffer);
	}else mm_mem_free(buffer);
}

#if defined(CONFIG_MM_SELFTEST)&&defined(ARCH_VMAP_SHARED)
/* Stacks of single pages always, as fragmented memory has them. */
bool mm_stack_test_pages;
REGISTER_EARLY_CMDLINE(stack_pages_test){
	.key="stack_pages_test",
	.type=cmd_cb_bool,
	.target.ptr=&mm_stack_test_pages,
	.val_len=sizeof(mm_stack_test_pages),
};
#endif

// whole pages for a kernel stack, freed with kvfree()
void*mm_stack_alloc(size_t size){
#if defined(CONFIG_MM_SELFTEST)&&defined(ARCH_VMAP_SHARED)
	if(mm_stack_test_pages&&mm_slab_is_ready())return vzalloc(size);
#endif
#ifdef ARCH_VMAP_SHARED
	return kvmalloc(size);
#else
	return mm_mem_alloc_align(PAGE_SIZE,size);
#endif
}

size_t mm_get_heap_size(void){
	return heap_size;
}

size_t mm_get_heap_usage(void){
	size_t used=mm_early_used();
	// pages the buddy allocator has handed out, slab pages included
	if(mm_page_total_count()>0)
		used+=(mm_page_total_count()-mm_page_free_count())*PAGE_SIZE;
	return used;
}
