/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vma-private.h"
#include<kernel/mm/pinned-range.h>

struct mm_pinned_region{
	page*pages;
	page**scattered;
	struct mm_pinned_region*parent;
	size_t offset;
	size_t npages;
	void*vmap;
	unsigned order;
	unsigned refs;
	mm_page_range*range;
};

#ifdef CONFIG_MM_SELFTEST
static void(*mm_pinned_test_release_hook)(mm_pinned_region*);

void mm_pinned_test_set_refs(mm_pinned_region*region,unsigned refs){
	if(region)__atomic_store_n(&region->refs,refs,__ATOMIC_RELEASE);
}

void mm_pinned_test_set_release_hook(void(*hook)(mm_pinned_region*)){
	mm_pinned_test_release_hook=hook;
}
#endif

static void free_scattered(mm_pinned_region*region){
	if(region->vmap)vfree(region->vmap);
	if(region->scattered){
		for(size_t i=0;i<region->npages;i++)if(region->scattered[i])free_page(region->scattered[i]);
		vfree(region->scattered);
	}
}

static mm_pinned_region*wrap_range(mm_page_range*range){
	mm_pinned_region*region=mm_slab_alloc_flags(sizeof(*region),0);
	if(!region){
		mm_page_range_unref(range);
		EPRET(ENOMEM);
	}
	*region=(mm_pinned_region){.refs=1,.range=range};
	memzero(mm_pinned_data(region),mm_pinned_size(region));
	return region;
}

static mm_pinned_region*allocate_range(const mm_page_range_request*request,bool compact){
	mm_page_range*range;
	if(compact)range=mm_page_range_alloc_compact(request);
	else range=mm_page_range_alloc(request);
	if(!range)return NULL;
	return wrap_range(range);
}

mm_pinned_region*mm_pinned_adopt_claimed(uintn_t start,size_t pages){
	mm_page_range*range=mm_page_range_adopt_claimed(start,pages);
	if(!range)return NULL;
	return wrap_range(range);
}

mm_pinned_region*mm_pinned_alloc_range(const mm_page_range_request*request){
	return allocate_range(request,false);
}

mm_pinned_region*mm_pinned_alloc_range_compact(const mm_page_range_request*request){
	return allocate_range(request,true);
}

mm_pinned_region*mm_pinned_alloc_range_compact_any(const mm_page_range_request*request){
	mm_page_range*range=mm_page_range_alloc_compact_any(request);
	if(!range)return NULL;
	return wrap_range(range);
}

static mm_pinned_region*alloc_block(unsigned order,uint32_t flags){
	mm_pinned_region*region;
	if(order>=MAX_ORDER)EPRET(EINVAL);
	if(!(region=zalloc(sizeof(*region))))return NULL;
	/* No MM_ALLOC_MOVABLE: backing is owned by the object, not by a VMA. */
	if(!(region->pages=alloc_pages_flags(order,flags))){
		free(region);
		return NULL;
	}
	region->order=order;
	region->refs=1;
	memset(mm_pinned_data(region),0,mm_pinned_size(region));
	return region;
}

mm_pinned_region*mm_pinned_alloc(unsigned order){
	return alloc_block(order,MM_ALLOC_DEFAULT);
}

mm_pinned_region*mm_pinned_alloc_upto(unsigned order){
	mm_pinned_region*region=alloc_block(order,MM_ALLOC_DEFAULT);
	while(!region&&order&&order<MAX_ORDER){
		order--;
		region=alloc_block(order,order?0:MM_ALLOC_DEFAULT);
	}
	return region;
}

mm_pinned_region*mm_pinned_slice(mm_pinned_region*region,size_t offset,size_t size){
	mm_pinned_region*slice;
	if(!region||!size||(offset|size)%PAGE_SIZE||offset>mm_pinned_size(region)||
		size>mm_pinned_size(region)-offset||!mm_pinned_phys(region))EPRET(EINVAL);
	if(!(slice=zalloc(sizeof(*slice))))EPRET(ENOMEM);
	slice->parent=mm_pinned_ref(region);
	slice->offset=offset;
	slice->npages=size/PAGE_SIZE;
	slice->refs=1;
	return slice;
}

mm_pinned_region*mm_pinned_alloc_scattered(size_t pages){
	mm_pinned_region*region;
	size_t i;
	if(!pages||pages>SIZE_MAX/sizeof(page*)||pages>SIZE_MAX/PAGE_SIZE)
		EPRET(EINVAL);
	if(!(region=zalloc(sizeof(*region))))EPRET(ENOMEM);
	if(!(region->scattered=vzalloc(pages*sizeof(*region->scattered))))goto fail;
	region->npages=pages;
	for(i=0;i<pages;i++)if(!(region->scattered[i]=alloc_page()))goto fail;
	if(!(region->vmap=vmap_pages(
		region->scattered,pages,(memory_map_flags){.num=MEM_FLAG_RW}
	)))goto fail;
	region->refs=1;
	memzero(region->vmap,pages*PAGE_SIZE);
	return region;
	fail:
	free_scattered(region);
	free(region);
	EPRET(ENOMEM);
}

mm_pinned_region*mm_pinned_ref(mm_pinned_region*region){
	if(region)__atomic_add_fetch(&region->refs,1,__ATOMIC_RELAXED);
	return region;
}

void mm_pinned_unref(mm_pinned_region*region){
	if(!region||__atomic_sub_fetch(&region->refs,1,__ATOMIC_ACQ_REL))return;
#ifdef CONFIG_MM_SELFTEST
	if(mm_pinned_test_release_hook)mm_pinned_test_release_hook(region);
	/* A test hook may take a fresh reference to keep the region mapped. */
	if(__atomic_load_n(&region->refs,__ATOMIC_ACQUIRE))return;
#endif
	if(region->parent)mm_pinned_unref(region->parent);
	else if(region->range)mm_page_range_unref(region->range);
	else if(region->scattered)free_scattered(region);
	else free_pages(region->pages,region->order);
	free(region);
}

uintn_t mm_pinned_phys(const mm_pinned_region*region){
	if(!region)return 0;
	if(region->parent)return mm_pinned_phys(region->parent)+region->offset;
	if(region->scattered)return 0;
	return region->range?mm_page_range_phys(region->range):page_to_phys(region->pages);
}

uintn_t mm_pinned_phys_at(const mm_pinned_region*region,size_t offset){
	if(!region||offset>=mm_pinned_size(region))return 0;
	if(region->parent)return mm_pinned_phys_at(region->parent,region->offset+offset);
	if(region->scattered)return page_to_phys(region->scattered[offset/PAGE_SIZE])+offset%PAGE_SIZE;
	return mm_pinned_phys(region)+offset;
}

void*mm_pinned_data(const mm_pinned_region*region){
	if(!region)return NULL;
	if(region->parent)return (uint8_t*)mm_pinned_data(region->parent)+region->offset;
	if(region->scattered)return region->vmap;
	return (void*)mm_phys_to_virt(mm_pinned_phys(region));
}

size_t mm_pinned_size(const mm_pinned_region*region){
	if(!region)return 0;
	if(region->parent)return region->npages*PAGE_SIZE;
	if(region->range)return mm_page_range_pages(region->range)*PAGE_SIZE;
	if(region->scattered)return region->npages*PAGE_SIZE;
	return (size_t)PAGE_SIZE<<region->order;
}

int mm_map_pinned(mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot){
	return mm_map_pinned_flags(mm,address,region,offset,size,prot,0);
}

static int map_pinned_flags(mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot,uint32_t flags,vm_area**released_out){
	vm_area*a;
	list*l;
	uintn_t end;
	size_t mapped=0;
	vm_area*released=NULL;
	int r=0;
	mm_invalidation range={0};
	if(!mm||!region||!size||(address|offset|size)%PAGE_SIZE)return EINVAL;
	if(offset>mm_pinned_size(region)||size>mm_pinned_size(region)-offset)return EINVAL;
	if(address<VIRT_USER_START||address>=VIRT_USER_END||size>VIRT_USER_END-address)return EINVAL;
	if(prot&~(VM_READ|VM_WRITE|VM_EXEC))return EINVAL;
	if(flags&~(VM_NOWRITE|VM_FIXED|VM_CRED_REVOKE|VM_NOINHERIT))return EINVAL;
	if((flags&VM_NOWRITE)&&(prot&VM_WRITE))return EACCES;
	end=address+size;
	/* Also callable under another mm's lock by mm_clone; never reclaim. */
	if(!(a=alloc_area_locked()))return ENOMEM;
	a->start=address;
	a->end=end;
	a->prot=prot;
	a->flags=VM_SHARED|VM_PINNED|(flags&(VM_NOWRITE|VM_CRED_REVOKE|VM_NOINHERIT));
	a->offset=offset;
	a->pinned=mm_pinned_ref(region);
	spinlock_lock(&mm->lock);
	if(flags&VM_FIXED){
		if((r=mm_notify_begin_locked(mm,&range,address,end,MM_INVALIDATE_UNMAP)))goto fail;
		if((r=unmap_areas_locked(mm,address,end,NULL,&released)))goto fail;
	}else if((l=list_first(mm->areas)))do{
		container_val(other,l,vm_area,node);
		if(other->start<end&&other->end>address){
			r=EEXIST;
			goto fail;
		}
	}while((l=list_next(l)));
	if(cache_areas_overlap_locked(mm,address,end)){
		r=EEXIST;
		goto fail;
	}
	if(!(flags&VM_FIXED)&&(r=mm_notify_begin_locked(mm,&range,address,end,MM_INVALIDATE_POPULATE)))goto fail;
	for(mapped=0;mapped<size;mapped+=PAGE_SIZE){
		r=mmu_map_virt_to_phy(
			mm->root,address+mapped,mm_pinned_phys_at(region,offset+mapped),PAGE_SIZE,
			prot_to_type(prot),prot_to_flags(prot)
		);
		if(r)goto fail;
	}
	insert_area_locked(mm,a);
	mm_mapped_pages_add_area(mm,a,size/PAGE_SIZE);
	for(size_t off=0;off<size;off+=PAGE_SIZE)arch_flush_tlb_after_map(address+off);
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	if(released_out)*released_out=released;
	else release_deferred_areas(released);
	return 0;
fail:
	for(size_t off=0;off<mapped;off+=PAGE_SIZE)mmu_unmap_virt(mm->root,address+off,PAGE_SIZE);
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	if(released_out)*released_out=released;
	else release_deferred_areas(released);
	mm_pinned_unref(a->pinned);
	free(a);
	return r;
}

int mm_map_pinned_flags(mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot,uint32_t flags){
	return map_pinned_flags(mm,address,region,offset,size,prot,flags,NULL);
}

int mm_map_pinned_flags_noflush(mm_struct*mm,uintn_t address,mm_pinned_region*region,size_t offset,size_t size,uint32_t prot,uint32_t flags,vm_area**released){
	return map_pinned_flags(mm,address,region,offset,size,prot,flags,released);
}
