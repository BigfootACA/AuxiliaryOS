/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_MM_VMA_VMA_PRIVATE_H
#define KERNEL_MM_VMA_VMA_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<list.h>
#include<kernel/mm/memory.h>
#include<platform.h>
#include<context.h>
#include<mmu.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include<kernel/task/cgroup.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/notifier.h>
#include<kernel/task/signal.h>
#include<kernel/mm/swap.h>
#include<kernel/mm/tlb.h>
#include<kernel/mm/filemap.h>
#include<kernel/mm/shmem.h>

static inline struct address_space*vma_file_mapping(const vm_area*a){
	return a&&a->backing?a->backing->f_mapping:NULL;
}

#ifndef HAVE_table_desc_protnone
#define table_desc_protnone(d) false
#endif

/* A resident leaf may be hardware-valid or a software PROT_NONE leaf. */
static inline bool table_desc_present(const table_desc*d){
	return d&&(d->valid||table_desc_protnone(d));
}

/*
 * Walking a region a page at a time, where to look next once va found no
 * page, d and lvl being what mmu_lookup_map_in() said of it: past the
 * whole span of a level whose table is not there, or the next page;
 * never past end. A region little of which was ever touched is walked in
 * what was touched, not in what was reserved.
 */
static inline uintn_t mm_walk_next(uintn_t va,const table_desc*d,uint8_t lvl,uintn_t end){
	uintn_t next=va+PAGE_SIZE;
	if(!d&&lvl<MMU_LAST_LEVEL){
		uintn_t span=MMU_BLOCK_SIZE(lvl);
		next=round_down(va,span)+span;
	}
	return next>va&&next<end?next:end;
}

extern vm_area*alloc_area_locked(void);
extern mm_struct*mm_alloc(void);
extern void mm_publish(mm_struct*mm);
extern memory_map_flags prot_to_flags(uint32_t prot);
extern memory_map_flags prot_to_ro_flags(uint32_t prot);
extern mem_type prot_to_type(uint32_t prot);
extern memory_map_flags direct_file_map_flags(const vm_area*a,uint32_t prot);
extern vm_area*find_area_locked(mm_struct*mm,uintn_t addr);
extern bool area_accessible(const vm_area*a);
extern int split_area_locked(mm_struct*mm,vm_area*a,uintn_t addr);
extern void insert_area_locked(mm_struct*mm,vm_area*n);
extern void remove_area_locked(mm_struct*mm,vm_area*area);
/* Translation cache regions are single pages in mm->cache_areas, not in the
 * sorted list. The caller grows the table first: inserting never allocates. */
extern vm_area*find_cache_area_locked(mm_struct*mm,uintn_t address);
extern void insert_cache_area_locked(mm_struct*mm,vm_area*area);
extern bool cache_areas_need_room(mm_struct*mm);
/* Swaps in a prepared bucket array of twice the size, returning the old one. */
extern list**grow_cache_areas_locked(mm_struct*mm,list**fresh);
extern bool cache_areas_overlap_locked(mm_struct*mm,uintn_t start,uintn_t end);
extern int populate_shared_file_page_locked(mm_struct*mm,vm_area*a,uintn_t va);
extern void defer_area_release_locked(vm_area*a,vm_area**released);
extern void*user_page_kaddr_locked(mm_struct*mm,vm_area*area,uintn_t address,bool write);
/* Resolve one user page, returning with mm->lock held on success. */
extern int mm_user_page_kaddr(mm_struct*mm,uintn_t address,bool write,void**out);
#ifdef CONFIG_MM_SELFTEST
extern void mm_user_access_test_set_hooks(completion*unlocked,completion*resume);
extern void mm_user_page_test_set_map_hooks(completion*entered,completion*resume);
extern void mm_nofault_test_set_map_hooks(completion*entered,completion*resume);
extern void mm_nofault_test_set_lock_probe(bool*held);
#endif

static inline void mm_mapped_pages_add(mm_struct*mm,size_t pages){
	if(!mm||!pages)return;
	mm->mapped_pages+=pages;
	if(mm->mapped_pages>mm->hiwater_rss)
		mm->hiwater_rss=mm->mapped_pages;
}

static inline size_t mm_area_pages(const vm_area*area){
	return area?(area->end-area->start)/PAGE_SIZE:0;
}

static inline size_t mm_area_text_pages(const mm_struct*mm,const vm_area*area){
	uintn_t start,end;
	if(!mm||!area||!mm->start_code||mm->end_code<=mm->start_code)return 0;
	start=MAX(area->start,round_down(mm->start_code,PAGE_SIZE));
	end=MIN(area->end,round_up(mm->end_code,PAGE_SIZE));
	return end>start?(end-start)/PAGE_SIZE:0;
}

static inline void mm_area_account_locked(mm_struct*mm,const vm_area*area){
	size_t pages=mm_area_pages(area);
	if(!mm||!area||!pages)return;
	mm->total_vm+=pages;
	if(mm->total_vm>mm->hiwater_vm)mm->hiwater_vm=mm->total_vm;
	if(area->flags&VM_LOCKED)mm->locked_vm+=pages;
	if(area->flags&VM_PINNED)mm->pinned_vm+=pages;
	if((area->prot&VM_WRITE)&&!(area->flags&(VM_SHARED|VM_GROWSDOWN)))
		mm->data_vm+=pages;
	if(area->flags&VM_GROWSDOWN)mm->stack_vm+=pages;
	if((area->prot&VM_EXEC)&&!(area->prot&VM_WRITE)&&
		!(area->flags&VM_GROWSDOWN)){
		size_t text=mm_area_text_pages(mm,area);
		mm->exec_vm+=text;
		mm->lib_vm+=pages-text;
	}
}

static inline void mm_area_unaccount_locked(mm_struct*mm,const vm_area*area){
	size_t pages=mm_area_pages(area);
	if(!mm||!area||!pages)return;
	mm->total_vm-=MIN(mm->total_vm,pages);
	if(area->flags&VM_LOCKED)mm->locked_vm-=MIN(mm->locked_vm,pages);
	if(area->flags&VM_PINNED)mm->pinned_vm-=MIN(mm->pinned_vm,pages);
	if((area->prot&VM_WRITE)&&!(area->flags&(VM_SHARED|VM_GROWSDOWN)))
		mm->data_vm-=MIN(mm->data_vm,pages);
	if(area->flags&VM_GROWSDOWN)mm->stack_vm-=MIN(mm->stack_vm,pages);
	if((area->prot&VM_EXEC)&&!(area->prot&VM_WRITE)&&
		!(area->flags&VM_GROWSDOWN)){
		size_t text=mm_area_text_pages(mm,area);
		mm->exec_vm-=MIN(mm->exec_vm,text);
		mm->lib_vm-=MIN(mm->lib_vm,pages-text);
	}
}

static inline void mm_area_resize_locked(mm_struct*mm,vm_area*area,
	uintn_t start,uintn_t end){
	if(!mm||!area)return;
	mm_area_unaccount_locked(mm,area);
	area->start=start;
	area->end=end;
	mm_area_account_locked(mm,area);
}

static inline void mm_area_flags_locked(mm_struct*mm,vm_area*area,
	uint32_t flags){
	if(!mm||!area||area->flags==flags)return;
	mm_area_unaccount_locked(mm,area);
	area->flags=flags;
	mm_area_account_locked(mm,area);
}

typedef enum mm_rss_class{
	MM_RSS_ANON,MM_RSS_FILE,MM_RSS_SHMEM,
}mm_rss_class;

static inline mm_rss_class mm_rss_classify(const vm_area*area,const page*p){
	if(p&&has_bit(p->flags,PAGE_FLAG_PRIVATE_FILE_DIRTY))return MM_RSS_ANON;
	if(area&&has_bit(area->flags,VM_ANON)&&!has_bit(area->flags,VM_SHARED))
		return MM_RSS_ANON;
	if(area&&((has_bit(area->flags,VM_ANON)&&has_bit(area->flags,VM_SHARED))||
		(area->backing&&shmem_file_is(area->backing))))return MM_RSS_SHMEM;
	return MM_RSS_FILE;
}

static inline void mm_rss_add(mm_struct*mm,mm_rss_class class,size_t pages){
	if(class==MM_RSS_ANON)mm->rss_anon_pages+=pages;
	else if(class==MM_RSS_SHMEM)mm->rss_shmem_pages+=pages;
	else mm->rss_file_pages+=pages;
}

static inline void mm_rss_sub(mm_struct*mm,mm_rss_class class,size_t pages){
	if(class==MM_RSS_ANON)mm->rss_anon_pages-=MIN(mm->rss_anon_pages,pages);
	else if(class==MM_RSS_SHMEM)mm->rss_shmem_pages-=MIN(mm->rss_shmem_pages,pages);
	else mm->rss_file_pages-=MIN(mm->rss_file_pages,pages);
}

static inline void mm_rss_move(mm_struct*mm,mm_rss_class old_class,
	mm_rss_class new_class){
	if(old_class==new_class)return;
	mm_rss_sub(mm,old_class,1);
	mm_rss_add(mm,new_class,1);
}

static inline void mm_mapped_pages_add_page(mm_struct*mm,const vm_area*area,
	const page*p){
	if(!mm||!area)return;
	mm_mapped_pages_add(mm,1);
	mm_rss_add(mm,mm_rss_classify(area,p),1);
}

static inline void mm_mapped_pages_add_area(mm_struct*mm,const vm_area*area,size_t pages){
	if(!mm||!area||!pages)return;
	mm_mapped_pages_add(mm,pages);
	mm_rss_add(mm,mm_rss_classify(area,NULL),pages);
}

static inline void mm_mapped_pages_reclassify(mm_struct*mm,const vm_area*area,
	const page*old,const page*next){
	mm_rss_class old_class,new_class;
	if(!mm||!area)return;
	old_class=mm_rss_classify(area,old);
	new_class=mm_rss_classify(area,next);
	mm_rss_move(mm,old_class,new_class);
}

static inline void mm_mapped_pages_sub_area_page(mm_struct*mm,const vm_area*area,
	const page*p){
	if(!mm||!area)return;
	mm->mapped_pages-=MIN(mm->mapped_pages,(size_t)1);
	mm_rss_sub(mm,mm_rss_classify(area,p),1);
}

static inline void mm_mapped_pages_sub_area(mm_struct*mm,const vm_area*area,size_t pages){
	if(!mm||!area||!pages)return;
	mm->mapped_pages-=MIN(mm->mapped_pages,pages);
	mm_rss_sub(mm,mm_rss_classify(area,NULL),pages);
}

extern bool mm_object_get(mm_struct*mm);
extern void mm_object_put(mm_struct*mm);
extern int mm_notifier_register_locked(mm_struct*mm,mm_notifier*subscription);
extern int mm_notify_begin_locked(mm_struct*mm,mm_invalidation*range,uintn_t start,uintn_t end,mm_invalidation_event event);
extern void mm_notify_end_locked(mm_invalidation*range);
extern int mm_break_cow_locked(mm_struct*mm,vm_area*area,uintn_t addr);
extern int unmap_areas_locked(mm_struct*mm,uintn_t start,uintn_t end,vm_area**prepared,vm_area**released);
extern void unmap_file_area_locked(mm_struct*mm,vm_area*a,uintn_t start,
	uintn_t end,bool even_cows);
extern void release_deferred_areas(vm_area*areas);
extern uintn_t find_free_area_locked(mm_struct*mm,uintn_t hint,size_t length);
extern void vma_file_link(mm_struct*mm,vm_area*a);
extern void vma_file_unlink(vm_area*a);

#endif
