/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "vma-index-test"
#include<defines.h>
#include<errno.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define INDEX_AREAS 128U
#define INDEX_ADDRESS 0x1000000U
#define CACHE_ADDRESS 0x20000000U

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static unsigned validate_node(avl_node*node,avl_node*parent,list**cursor,bool*valid,unsigned depth){
	if(!node)return 0;
	if(depth>32){
		*valid=false;
		return 0;
	}
	vm_area*area=container_of(node,vm_area,index);
	unsigned left=validate_node(node->left,node,cursor,valid,depth+1);
	*valid&=node->parent==parent&&*cursor==&area->node&&area->start<area->end;
	if(*cursor){
		list*previous=list_prev(*cursor);
		if(previous){
			vm_area*before=container_of(previous,vm_area,node);
			*valid&=before->end<=area->start;
		}
		*cursor=list_next(*cursor);
	}
	unsigned right=validate_node(node->right,node,cursor,valid,depth+1);
	unsigned height=1+MAX(left,right);
	*valid&=left<=right+1&&right<=left+1&&node->height==height;
	return height;
}

static bool indexed(mm_struct*mm){
	bool valid=true;
	spinlock_lock(&mm->lock);
	list*cursor=list_first(mm->areas);
	(void)validate_node(mm->area_index.node,NULL,&cursor,&valid,0);
	valid&=!cursor;
	for(unsigned i=0;i<ARRAY_SIZE(mm->lookup_areas);i++)if(mm->lookup_areas[i]){
		bool found=false;
		for(list*l=list_first(mm->areas);l;l=list_next(l))if(l==&mm->lookup_areas[i]->node)found=true;
		valid&=found;
	}
	spinlock_unlock(&mm->lock);
	return valid;
}

static void lookup_intervals(mm_struct*mm){
	for(unsigned i=0;i<INDEX_AREAS;i++){
		unsigned key=(i*53U)&(INDEX_AREAS-1U);
		uintn_t address=INDEX_ADDRESS+key*5*PAGE_SIZE;
		spinlock_lock(&mm->lock);
		vm_area*area=mm_find_area_locked(mm,address+2*PAGE_SIZE);
		bool found=area&&area->start==address&&area->end==address+3*PAGE_SIZE;
		bool hole=!mm_find_area_locked(mm,address+3*PAGE_SIZE);
		spinlock_unlock(&mm->lock);
		check(found,"index finds an interval from its last page");
		check(hole,"an interval's exclusive end and following hole never match");
	}
}

static int vma_index_selftest(void){
	passed=failed=0;
	mm_struct*mm=mm_new(),*clone=NULL;
	mm_pinned_region*memory=mm_pinned_alloc(2);
	if(!check(mm&&memory,"prepare real pinned RAM and an empty indexed MM"))goto done;
	for(unsigned i=0;i<INDEX_AREAS;i++){
		unsigned key=(i*53U)&(INDEX_AREAS-1U);
		uintn_t address=INDEX_ADDRESS+key*5*PAGE_SIZE;
		if(!check(!mm_map_pinned(mm,address,memory,0,3*PAGE_SIZE,VM_READ|VM_WRITE),"map disordered nonoverlapping pinned intervals"))goto done;
		if(!check(indexed(mm),"tree and sorted lifetime list agree after every insertion"))goto done;
	}
	lookup_intervals(mm);
	for(unsigned i=0;i<INDEX_AREAS;i++){
		uintn_t address=INDEX_ADDRESS+i*5*PAGE_SIZE;
		int error=mm_protect_pinned(mm,address+PAGE_SIZE,PAGE_SIZE,VM_READ);
		if(!check(!error,"split an indexed pinned interval at both protection boundaries"))goto done;
		if(!check(indexed(mm),"protection splits publish complete ordered index nodes"))goto done;
		if(!check(!mm_protect_pinned(mm,address+PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE),"restore protection and merge the indexed neighbors"))goto done;
		if(!check(indexed(mm),"merging retires the removed tree nodes and exact lookup hints"))goto done;
	}
	clone=mm_clone(mm);
	if(!check(clone&&indexed(clone)&&indexed(mm),"cloning rebuilds an independent index without copied node linkage"))goto done;
	lookup_intervals(clone);
	mm_unref(clone);
	clone=NULL;
	for(unsigned i=0;i<INDEX_AREAS;i++){
		unsigned key=(i*53U)&(INDEX_AREAS-1U);
		uintn_t address=INDEX_ADDRESS+key*5*PAGE_SIZE;
		if(!check(!mm_unmap_pinned(mm,address,PAGE_SIZE),"trim the head of a real pinned interval"))goto done;
		bool trimmed=indexed(mm)&&!mm_find_area(mm,address)&&mm_find_area(mm,address+PAGE_SIZE);
		if(!check(trimmed,"live range changes preserve index ordering and hole checks"))goto done;
		if(!check(!mm_unmap_pinned(mm,address+PAGE_SIZE,2*PAGE_SIZE),"remove the remaining indexed interval"))goto done;
		if(!check(indexed(mm),"arbitrary removal preserves list/tree membership and balance"))goto done;
	}
	check(!mm->areas&&!mm->area_index.node,"complete interval removal empties both data structures");
	for(unsigned i=0;i<INDEX_AREAS;i++){
		unsigned key=(i*53U)&(INDEX_AREAS-1U);
		int error=mm_map_pinned_cached_page(mm,CACHE_ADDRESS+key*PAGE_SIZE,memory,0,VM_READ|VM_WRITE);
		if(!check(!error,"populate real derived cached mappings through the shared index"))goto done;
	}
	if(!check(!mm_invalidate_pinned_cache(mm)&&indexed(mm),"TLBI retirement retains an ordered reusable cache index"))goto done;
	for(unsigned i=0;i<INDEX_AREAS;i++){
		unsigned key=(i*53U)&(INDEX_AREAS-1U);
		int error=mm_map_pinned_cached_page(mm,CACHE_ADDRESS+key*PAGE_SIZE,memory,PAGE_SIZE,VM_READ);
		if(!check(!error,"reuse invalidated cache VMAs with different backing and permissions"))goto done;
	}
	check(!mm_unmap_area(mm,CACHE_ADDRESS,INDEX_AREAS*PAGE_SIZE)&&indexed(mm)&&!mm->area_index.node,"bulk cache removal retires every index node");
done:
	mm_unref(clone);
	mm_unref(mm);
	mm_pinned_unref(memory);
	log_info("VMA index self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(vma_index,"vma-index","VMA index lookup, splits, merges, clone and cached reuse",vma_index_selftest,SELFTEST_DEFAULT);
