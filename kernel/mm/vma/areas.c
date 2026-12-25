/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * User address spaces and their regions
 *
 */

#define TAG "vma"
#include"vma-private.h"
#include<kernel/mm/cache.h>
#include<kernel/security/security.h>
#include <kernel/ns/capable.h>

static spinlock mm_ref_lock=spinlock_initiator;
static spinlock mm_registry_lock=spinlock_initiator;
static list*mm_registry;
static uint64_t mm_id_next;

static mm_struct*mm_registry_get_from_locked(list*l){
	for(;l;l=list_next(l)){
		container_val(mm,l,mm_struct,registry);
		if(mm_ref(mm))return mm;
	}
	return NULL;
}

int mm_snapshot_refs(mm_struct***out,size_t*count){
	mm_struct**items;
	size_t capacity,n=0;
	if(!out||!count)RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		spinlock_lock(&mm_registry_lock);
		capacity=0;
		for(list*l=list_first(mm_registry);l;l=list_next(l))capacity++;
		spinlock_unlock(&mm_registry_lock);
		if(!capacity)return 0;
		if(capacity>SIZE_MAX/sizeof(*items))RET(EOVERFLOW);
		if(!(items=malloc(capacity*sizeof(*items))))RET(ENOMEM);
		bool overflow=false;
		spinlock_lock(&mm_registry_lock);
		for(list*l=list_first(mm_registry);l;l=list_next(l)){
			mm_struct*mm=container_of(l,mm_struct,registry);
			if(n==capacity){overflow=true;break;}
			if(mm_ref(mm))items[n++]=mm;
		}
		spinlock_unlock(&mm_registry_lock);
		if(!overflow){
			for(size_t i=1;i<n;i++){
				mm_struct*item=items[i];
				size_t j=i;
				while(j&&items[j-1]->id>item->id){
					items[j]=items[j-1];
					j--;
				}
				items[j]=item;
			}
			*out=items,*count=n;
			return 0;
		}
		while(n)mm_unref(items[--n]);
		free(items);
	}
	RET(EAGAIN);
}

/* mm->lock is a spinlock, so growing a slab here must never reclaim or sleep. */
vm_area*alloc_area_locked(void){
	vm_area*a=mm_slab_alloc_flags(sizeof(*a),0);
	if(a)memzero(a,sizeof(*a));
	return a;
}

/* Device and pinned views have no managed page to make resident. */
static bool area_populatable(const vm_area*a){
	return a&&!(a->flags&(VM_PFNMAP|VM_PINNED|VM_PINNED_CACHE));
}

/* Nothing is faulted in where nothing may be accessed, as in PROT_NONE. */
bool area_accessible(const vm_area*a){
	return a&&(a->prot&(VM_READ|VM_WRITE|VM_EXEC));
}

static bool test_area_access_tracking;
static mm_struct*test_area_access_mm;
static size_t test_unlocked_area_accesses;

void mm_vma_test_track_area_accesses(mm_struct*mm,bool enable){
	if(!enable){
		__atomic_store_n(&test_area_access_tracking,false,__ATOMIC_RELEASE);
		__atomic_store_n(&test_area_access_mm,NULL,__ATOMIC_RELEASE);
		return;
	}
	__atomic_store_n(&test_area_access_mm,mm,__ATOMIC_RELEASE);
	__atomic_store_n(&test_unlocked_area_accesses,0,__ATOMIC_RELEASE);
	__atomic_store_n(&test_area_access_tracking,true,__ATOMIC_RELEASE);
}

size_t mm_vma_test_unlocked_area_accesses(void){
	return __atomic_load_n(&test_unlocked_area_accesses,__ATOMIC_ACQUIRE);
}

void mm_vma_test_note_area_access(mm_struct*mm){
	if(mm&&__atomic_load_n(&test_area_access_tracking,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&test_area_access_mm,__ATOMIC_ACQUIRE)==mm&&
		!spinlock_locked(&mm->lock))
		__atomic_add_fetch(&test_unlocked_area_accesses,1,__ATOMIC_RELAXED);
}

static size_t locked_pages_locked(mm_struct*mm){
	size_t pages=0;
	if(!mm)return 0;
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(has_bit(a->flags,VM_LOCKED)&&area_populatable(a))
			pages+=(a->end-a->start)/PAGE_SIZE;
	}
	return pages;
}

size_t mm_locked_pages(mm_struct*mm){
	size_t pages;
	if(!mm)return 0;
	spinlock_lock(&mm->lock);
	pages=locked_pages_locked(mm);
	spinlock_unlock(&mm->lock);
	return pages;
}

size_t mm_locked_pages_in_range(mm_struct*mm,uintn_t start,size_t len){
	uintn_t end;
	size_t pages=0;
	if(!mm||!len||start%PAGE_SIZE||len>UINTN_MAX-start)return 0;
	end=round_up(start+len,PAGE_SIZE);
	if(end>VIRT_USER_END)return 0;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(!has_bit(a->flags,VM_LOCKED)||!area_populatable(a))continue;
		uintn_t first=MAX(a->start,start);
		uintn_t last=MIN(a->end,end);
		if(first<last)pages+=(last-first)/PAGE_SIZE;
	}
	spinlock_unlock(&mm->lock);
	return pages;
}

size_t mm_virtual_pages(mm_struct*mm){
	size_t pages;
	if(!mm)return 0;
	spinlock_lock(&mm->lock);
	pages=mm->total_vm;
	spinlock_unlock(&mm->lock);
	return pages;
}

/* MCL_FUTURE charges a new region before it is inserted. */
static int future_lock_check_locked(mm_struct*mm,size_t pages){
	task*t=task_current();
	uint64_t limit;
	if (!t || task_capable(t, NS_CAP_IPC_LOCK))
		return 0;
	limit=t->rlimits[TASK_RLIMIT_MEMLOCK].cur;
	if((uint64_t)pages+locked_pages_locked(mm)>limit/PAGE_SIZE)return EAGAIN;
	return 0;
}

int mm_future_lock_check(mm_struct*mm,size_t len){
	int r;
	if(unlikely(!mm||!len||len>UINTN_MAX-(PAGE_SIZE-1)))return EINVAL;
	spinlock_lock(&mm->lock);
	r=mm->lock_future?
		future_lock_check_locked(mm,round_up(len,PAGE_SIZE)/PAGE_SIZE):0;
	spinlock_unlock(&mm->lock);
	return r;
}

int mm_future_lock_area(mm_struct*mm,uintn_t start,size_t len){
	uintn_t end;
	bool lock,onfault;
	int r=0;
	if(unlikely(!mm||!len||start%PAGE_SIZE||len>UINTN_MAX-start))
		return EINVAL;
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end>VIRT_USER_END))return ENOMEM;
	spinlock_lock(&mm->lock);
	lock=mm->lock_future;
	onfault=mm->lock_future_onfault;
	if(lock)r=future_lock_check_locked(mm,(end-start)/PAGE_SIZE);
	spinlock_unlock(&mm->lock);
	if(!r&&lock)r=mm_lock_area(mm,start,len,true,!onfault);
	return r;
}

// turn region protection into the flags the mapping code understands
memory_map_flags prot_to_flags(uint32_t prot){
	memory_map_flags f={.num=0};
	if(has_bit(prot,VM_READ))f.num|=MEM_FLAG_READABLE;
	if(has_bit(prot,VM_WRITE))f.num|=MEM_FLAG_WRITABLE;
	if(has_bit(prot,VM_EXEC))f.num|=MEM_FLAG_EXECUTABLE;
	/*
	* Write implies read at the hardware level: clearing readable clears
	* the access flag instead of the permission bits, which turns a
	* write-only mapping into an access flag fault nobody handles.
	*/
	if(has_bit(prot,VM_WRITE))f.num|=MEM_FLAG_READABLE;
	return f;
}

// the read only form of a region's protection, for a shared or COW mapping
memory_map_flags prot_to_ro_flags(uint32_t prot){
	memory_map_flags f=prot_to_flags(prot);
	f.num&=~MEM_FLAG_WRITABLE;
	return f;
}

mem_type prot_to_type(uint32_t prot){
	return has_bit(prot,VM_EXEC)?MEM_USER_CODE:MEM_USER;
}

memory_map_flags direct_file_map_flags(const vm_area*a,uint32_t prot){
	memory_map_flags flags=prot_to_flags(prot);
	if(a&&has_bit(a->flags,VM_SHARED)&&file_mapping_uncached(a->backing))flags.num|=MEM_FLAG_UNCACHED;
	return flags;
}

mm_struct*mm_alloc(void){
	mm_struct*mm;
	if(unlikely(!(mm=zalloc(sizeof(mm_struct)))))EPRET(ENOMEM);
	mm->lock=(spinlock)spinlock_initiator;
	mutex_init(&mm->exec_lock,"mm-exec");
	mm->cred_lock=(spinlock)spinlock_initiator;
	mm->id=__atomic_add_fetch(&mm_id_next,1,__ATOMIC_RELAXED);
	mm->refcnt=1;
	mm->object_refs=1;
	mm->map_generation=1;
	if(unlikely(!(mm->root=mmu_alloc_tbl()))){
		free(mm);
		EPRET(ENOMEM);
	}
	int error=security_blob_alloc(SECURITY_BLOB_MM,&mm->security);
	if(!error)error=security_mm_alloc(mm);
	if(error){
		security_mm_free(mm);
		security_blob_free(mm->security);
		mmu_free_tbl(mm->root);
		free(mm);
		EPRET(error);
	}
	mm->stack_top=VIRT_USER_STACK_TOP;
	return mm;
}

void mm_publish(mm_struct*mm){
	if(unlikely(!mm))return;
	spinlock_lock(&mm_registry_lock);
	if(!mm->registered){
		list_obj_insert(&mm_registry,&mm->registry);
		mm->registered=true;
	}
	spinlock_unlock(&mm_registry_lock);
}

mm_struct*mm_new(void){
	mm_struct*mm=mm_alloc();
	if(likely(mm))mm_publish(mm);
	return mm;
}

mm_struct*mm_ref(mm_struct*mm){
	if(likely(mm)){
		uintn_t flags=spinlock_lock_irqsave(&mm_ref_lock);
		if(likely(mm->refcnt>0))mm->refcnt++;
		else mm=NULL;
		spinlock_unlock_irqrestore(&mm_ref_lock,flags);
	}
	return mm;
}

bool mm_object_get(mm_struct*mm){
	uintn_t flags=spinlock_lock_irqsave(&mm_ref_lock);
	bool live=mm->refcnt>0;
	if(live)mm->object_refs++;
	spinlock_unlock_irqrestore(&mm_ref_lock,flags);
	return live;
}

void mm_object_put(mm_struct*mm){
	uintn_t flags=spinlock_lock_irqsave(&mm_ref_lock);
	bool last=!--mm->object_refs;
	spinlock_unlock_irqrestore(&mm_ref_lock,flags);
	if(last){security_mm_free(mm);security_blob_free(mm->security);free(mm);}
}

// pages mapped one after another, unmapped in one call at most
#define UNMAP_RUN_MAX 128U

/*
 * The run of n pages from start unmapped, then each let go of. One call
 * for the run: an unmap pays for looking at and maintaining the tables
 * it passes through once a call, not once a page. A run that will not
 * go at once goes a page at a time, as it always did.
 */
static void unmap_run(mm_struct*mm,vm_area*a,uintn_t start,page**pages,size_t n){
	bool whole;
	if(!n)return;
#if defined(HAVE_mmu_clear_page_leaf_deferred)
	/*
	 * Released, nothing runs in it any more, and mm_unref flushes the TLB
	 * once its tables are gone: each entry is cleared without a broadcast
	 * flush of its own, which made an exit cost one per page it mapped.
	 */
	if(__atomic_load_n(&mm->released,__ATOMIC_ACQUIRE)){
#if defined(HAVE_mmu_clear_page_leaves_deferred)
		// every page of the run was found mapped, so one lookup finds a table's worth
		for(size_t i=0,count;i<n;i+=count){
			uintn_t va=start+i*PAGE_SIZE,span=MMU_BLOCK_SIZE(MMU_LAST_LEVEL-1);
			uint8_t lvl;
			count=MIN(n-i,(span-(va&(span-1)))/PAGE_SIZE);
			table_desc*d=mmu_lookup_map_in(mm->root,va,&lvl);
			if(table_desc_present(d)&&lvl==MMU_LAST_LEVEL)mmu_clear_page_leaves_deferred(d,count);
		}
#else
		for(size_t i=0;i<n;i++){
			uintn_t va=start+i*PAGE_SIZE;
			uint8_t lvl;
			table_desc*d=mmu_lookup_map_in(mm->root,va,&lvl);
			if(table_desc_present(d)&&lvl==MMU_LAST_LEVEL)mmu_clear_page_leaf_deferred(d);
		}
#endif
		whole=true;
	}else{
		whole=mmu_unmap_virt(mm->root,start,n*PAGE_SIZE)==0;
	}
#else
	whole=mmu_unmap_virt(mm->root,start,n*PAGE_SIZE)==0;
#endif
	for(size_t i=0;i<n;i++){
		if(!whole&&mmu_unmap_virt(mm->root,start+i*PAGE_SIZE,PAGE_SIZE)!=0){
			pages[i]=NULL;
			continue;
		}
		mm_mapped_pages_sub_area_page(mm,a,pages[i]);
		if(mm->mapped_pages>mm->hiwater_rss)mm->hiwater_rss=mm->mapped_pages;
	}
	/*
	* A copy-on-write page is shared with another address space,
	* so dropping our mapping only drops one reference. The page
	* itself goes when the last sharer lets go of it.
	*/
	page_drop_run(pages,n,mm,start);
	for(size_t i=0;i<n;i++)if(pages[i])free_page(pages[i]);
}

// release every page a region has mapped, mm->lock must be held
static void unmap_area_pages(mm_struct*mm,vm_area*a){
	page*run[UNMAP_RUN_MAX];
	uintn_t va,run_start=0;
	size_t n=0;
	uint8_t lvl;
	table_desc*d;
	// what of it is swapped out, in one look through the swap slots
	size_t swapped=mm_swap_discard_range(mm,a->start,a->end);
	mm->swapped_pages-=MIN(swapped,mm->swapped_pages);
	for(va=a->start;va<a->end;){
		if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!table_desc_present(d)||lvl!=MMU_LAST_LEVEL){
			// a hole ends the run
			unmap_run(mm,a,run_start,run,n);
			n=0;
			va=mm_walk_next(va,d,lvl,a->end);
			continue;
		}
		if(n==UNMAP_RUN_MAX){
			unmap_run(mm,a,run_start,run,n);
			n=0;
		}
		if(!n)run_start=va;
		run[n++]=(a->flags&(VM_PFNMAP|VM_PINNED))?NULL:
			phys_to_page(ADDR_FROM_PAGE(d->page));
		va+=PAGE_SIZE;
	}
	unmap_run(mm,a,run_start,run,n);
}

void unmap_file_area_locked(
	mm_struct*mm,vm_area*a,uintn_t start,uintn_t end,bool even_cows
){
	if(!mm||!a)return;
	start=round_down(start,PAGE_SIZE);
	end=round_up(end,PAGE_SIZE);
	for(uintn_t va=start;va<end;va+=PAGE_SIZE){
		uint8_t level;
		table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
		if(!table_desc_present(d)||level!=MMU_LAST_LEVEL)continue;
		page*p=phys_to_page(ADDR_FROM_PAGE(d->page));
		if(!even_cows&&has_bit(a->flags,VM_PRIVATE)&&p&&
			!(p->flags&PAGE_FLAG_FILECACHE))continue;
		vm_area cut=*a;
		cut.start=va,cut.end=va+PAGE_SIZE;
		unmap_area_pages(mm,&cut);
	}
}

void defer_area_release_locked(vm_area*a,vm_area**released){
	a->node.prev=NULL;
	a->node.next=*released?&(*released)->node:NULL;
	if(*released)(*released)->node.prev=&a->node;
	*released=a;
}

static void retire_area_locked(mm_struct*mm,vm_area*a,vm_area**released){
	for(unsigned i=0;i<ARRAY_SIZE(mm->lookup_areas);i++)if(mm->lookup_areas[i]==a)mm->lookup_areas[i]=NULL;
	unmap_area_pages(mm,a);
	defer_area_release_locked(a,released);
}

void mm_release_deferred_areas(vm_area*areas){
	release_deferred_areas(areas);
}

void release_deferred_areas(vm_area*areas){
	while(areas){
		vm_area*a=areas;
		areas=a->node.next?container_of(a->node.next,vm_area,node):NULL;
		if(a->backing)file_unref(a->backing);
		mempolicy_put(a->mempolicy);
		mm_pinned_unref(a->pinned);
		free(a);
	}
}

#define CACHE_AREAS_INITIAL 64U

static uint64_t cache_hash(uintn_t page){
	return (uint64_t)(page>>PAGE_SIZE_BITS)*UINT64_C(0x9e3779b97f4a7c15);
}

vm_area*find_cache_area_locked(mm_struct*mm,uintn_t address){
	if(!mm->cache_areas.count)return NULL;
	uintn_t page=round_down(address,PAGE_SIZE);
	for(list*l=hashmap_bucket(&mm->cache_areas,cache_hash(page));l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(a->start==page)return a;
	}
	return NULL;
}

bool cache_areas_need_room(mm_struct*mm){
	return !mm->cache_areas.nbuckets||mm->cache_areas.count>=mm->cache_areas.nbuckets*HASHMAP_LOAD;
}

list**grow_cache_areas_locked(mm_struct*mm,list**fresh){
	list**old=mm->cache_areas.buckets;
	size_t count=mm->cache_areas.nbuckets;
	mm->cache_areas.buckets=fresh;
	mm->cache_areas.nbuckets=count?count*2:CACHE_AREAS_INITIAL;
	mm->cache_areas.count=0;
	for(size_t i=0;i<count;i++)while(old[i]){
		container_val(a,old[i],vm_area,node);
		list_obj_strip(&old[i],&a->node);
		hashmap_add(&mm->cache_areas,&a->node,cache_hash(a->start));
	}
	return old;
}

void insert_cache_area_locked(mm_struct*mm,vm_area*area){
	hashmap_add(&mm->cache_areas,&area->node,cache_hash(area->start));
}

static void remove_cache_area_locked(mm_struct*mm,vm_area*area,vm_area**released){
	hashmap_del(&mm->cache_areas,&area->node,cache_hash(area->start));
	retire_area_locked(mm,area,released);
}

bool cache_areas_overlap_locked(mm_struct*mm,uintn_t start,uintn_t end){
	if(!mm->cache_areas.count)return false;
	/* Probe the pages of a short range, or scan a smaller cache. */
	if((end-start)/PAGE_SIZE<=mm->cache_areas.count){
		for(uintn_t page=start;page<end;page+=PAGE_SIZE)if(find_cache_area_locked(mm,page))return true;
		return false;
	}
	for(size_t i=0;i<mm->cache_areas.nbuckets;i++)for(list*l=mm->cache_areas.buckets[i];l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(a->start>=start&&a->start<end)return true;
	}
	return false;
}

static void unmap_cache_areas_locked(mm_struct*mm,uintn_t start,uintn_t end,vm_area**released){
	if(!mm->cache_areas.count)return;
	if((end-start)/PAGE_SIZE<=mm->cache_areas.count){
		for(uintn_t page=start;page<end;page+=PAGE_SIZE){
			vm_area*a=find_cache_area_locked(mm,page);
			if(a)remove_cache_area_locked(mm,a,released);
		}
		return;
	}
	for(size_t i=0;i<mm->cache_areas.nbuckets;i++){
		list*l=mm->cache_areas.buckets[i],*next;
		for(;l;l=next){
			next=list_next(l);
			container_val(a,l,vm_area,node);
			if(a->start>=start&&a->start<end)remove_cache_area_locked(mm,a,released);
		}
	}
}

void mm_unref(mm_struct*mm){
	list*l,*n;
	vm_area*released=NULL;
	if(unlikely(!mm))return;
	uintn_t flags=spinlock_lock_irqsave(&mm_ref_lock);
	if(unlikely(mm->refcnt<=0)){
		spinlock_unlock_irqrestore(&mm_ref_lock,flags);
		return;
	}
	mm->refcnt--;
	if(mm->refcnt>0){
		spinlock_unlock_irqrestore(&mm_ref_lock,flags);
		return;
	}
	__atomic_store_n(&mm->released,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&mm_ref_lock,flags);
	spinlock_lock(&mm_registry_lock);
	if(mm->registered){
		list_obj_strip(&mm_registry,&mm->registry);
		mm->registered=false;
	}
	spinlock_unlock(&mm_registry_lock);
	spinlock_lock(&mm->lock);
	mm_invalidation range={0};
	int notified=mm_notify_begin_locked(mm,&range,VIRT_USER_START,VIRT_USER_END,MM_INVALIDATE_RELEASE);
	if((l=list_first(mm->areas)))do{
		n=list_next(l);
		container_val(a,l,vm_area,node);
		remove_area_locked(mm,a);
		retire_area_locked(mm,a,&released);
	}while((l=n));
	unmap_cache_areas_locked(mm,VIRT_USER_START,VIRT_USER_END,&released);
	list**buckets=mm->cache_areas.buckets;
	mm->cache_areas=hashmap_initiator;
	mm_notify_end_locked(&range);
	mmu_table*root=mm->root;
	mm->root=NULL;
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	/*
	* Every leaf mapping is gone, so this only reclaims the tables
	* themselves. The hardware root level is architecture-defined.
	*/
	if(root)mmu_free_tbl_rec(root,MMU_ROOT_LEVEL);
	file_read_guard_release(mm->exec_guard);
	free(buckets);
	mm_swap_drop_mm(mm);
	// a full flush, the address space this ASID described is gone
	arch_flush_tlb_all();
	if(notified)log_warn("source MM release reported secondary translation error: %s",strerror(notified));
	mm_object_put(mm);
}

void mm_activate(mm_struct*mm){
	if(unlikely(!mm||!mm->root))return;
	arch_mmu_activate(mm->root);
}

void mm_deactivate(void){
	arch_mmu_deactivate();
}

uintn_t find_free_area_locked(mm_struct*mm,uintn_t hint,size_t len){
	list*l;
	uintn_t cur;
	if(unlikely(!mm||len==0))return 0;
	len=round_up(len,PAGE_SIZE);
	cur=hint?round_down(hint,PAGE_SIZE):VIRT_USER_MMAP_BASE;
	if(cur<VIRT_USER_START)cur=VIRT_USER_START;
	uintn_t limit=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE;
	if(cur>=limit||len>limit-cur)return 0;
	for(;;){
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
			// regions are sorted, so the first gap that fits is the lowest
			if(a->end<=cur)continue;
			if(a->start>=cur+len)break;
			cur=a->end;
			if(cur>=limit||len>limit-cur)return 0;
		}while((l=list_next(l)));
		/*
		 * Architecture-reserved holes can move the candidate past a VMA
		 * that ended the first scan. Restart the sorted scan after every
		 * such move so the returned range is free in both namespaces.
		 */
		if(mm_arch_user_range_valid(cur,len))break;
		if(cur>limit-PAGE_SIZE)return 0;
		cur+=PAGE_SIZE;
		if(len>limit-cur)return 0;
	}
	// leave the stack region alone
	if(cur+len>VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE)return 0;
	return cur;
}

static int map_area_unmapped(mm_struct*mm,uintn_t hint,size_t len,
	uint32_t prot,uint32_t flags,file*backing,off_t offset,uintn_t*address,
	bool future
){
	vm_area*a;
	uintn_t start;
	bool exact=flags&VM_FIXED;
	bool populate=false;
	int r=0;
	if(!mm||!address||!len||len>UINTN_MAX-(PAGE_SIZE-1))return EINVAL;
	if(exact&&(!hint||hint%PAGE_SIZE))return EINVAL;
	if(!(a=zalloc(sizeof(*a))))return ENOMEM;
	len=round_up(len,PAGE_SIZE);
	a->prot=prot,a->flags=flags,a->offset=offset;
	a->backing=backing?file_ref(backing):NULL;
	spinlock_lock(&mm->lock);
	if(future&&mm->lock_future){
		r=future_lock_check_locked(mm,len/PAGE_SIZE);
		if(!r&&area_populatable(a)){
			a->flags|=VM_LOCKED;
			populate=!mm->lock_future_onfault;
		}
	}
	start=0;
	if(!r){
		start=find_free_area_locked(mm,hint,len);
		if(exact&&start!=hint)start=0;
		if(start){
			a->start=start,a->end=start+len;
			insert_area_locked(mm,a);
		}
	}
	spinlock_unlock(&mm->lock);
	if(!start){
		if(a->backing)file_unref(a->backing);
		free(a);
		if(r)return r;
		return exact?EEXIST:ENOMEM;
	}
	*address=start;
	if(populate)(void)mm_populate_area(mm,start,len);
	return 0;
}

int mm_map_area_unmapped(mm_struct*mm,uintn_t hint,size_t len,
	uint32_t prot,uint32_t flags,file*backing,off_t offset,uintn_t*address
){
	return map_area_unmapped(
		mm,hint,len,prot,flags,backing,offset,address,true
	);
}

int mm_map_area_unmapped_reserved(mm_struct*mm,uintn_t hint,size_t len,
	uint32_t prot,uint32_t flags,file*backing,off_t offset,uintn_t*address
){
	return map_area_unmapped(
		mm,hint,len,prot,flags,backing,offset,address,false
	);
}

uintn_t mm_adjust_brk(mm_struct*mm,uintn_t address){
	vm_area*area=NULL;
	vm_area*released=NULL;
	uintn_t old,want,start;
	bool populate=false;
	int error=0;
	mm_invalidation range={0};
	if(unlikely(!mm))return 0;
	if(address&&unlikely(!(area=zalloc(sizeof(*area))))){
		spinlock_lock(&mm->lock);
		old=mm->brk_end;
		spinlock_unlock(&mm->lock);
		return old;
	}
	spinlock_lock(&mm->lock);
	old=mm->brk_end;
	if(!address){
		want=old;
		goto done;
	}
	want=round_up(address,PAGE_SIZE);
	if(want<mm->brk_start||want>=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE){
		want=old;
		goto done;
	}
	if(want>old){
		area->prot=VM_READ|VM_WRITE;
		area->flags=VM_PRIVATE|VM_ANON;
		if(mm->lock_future){
			error=future_lock_check_locked(mm,(want-old)/PAGE_SIZE);
			if(error){
				want=old;
				goto done;
			}
			if(area_populatable(area)){
				area->flags|=VM_LOCKED;
				populate=!mm->lock_future_onfault;
			}
		}
		start=find_free_area_locked(mm,old,want-old);
		if(start!=old){
			want=old;
			populate=false;
			goto done;
		}
		area->start=old;
		area->end=want;
		insert_area_locked(mm,area);
		area=NULL;
		mm->map_generation++;
		mm->brk_end=want;
	}else if(want<old){
		error=mm_notify_begin_locked(
			mm,&range,want,old,MM_INVALIDATE_UNMAP
		);
		if(!error)error=unmap_areas_locked(mm,want,old,NULL,&released);
		mm_notify_end_locked(&range);
		if(error){
			want=old;
			goto done;
		}
		mm->map_generation++;
		mm->brk_end=want;
	}
done:
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	if(area)free(area);
	if(populate)(void)mm_populate_area(mm,old,want-old);
	return want;
}

int mm_map_area(
	mm_struct*mm,
	uintn_t start,
	size_t len,
	uint32_t prot,
	uint32_t flags,
	file*backing,
	off_t offset
){
	vm_area*a;
	vm_area*released=NULL;
	uintn_t end;
	bool populate=false;
	int error=0;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	if(start>=VIRT_USER_END||len>VIRT_USER_END-start)RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(start<VIRT_USER_START))RET(EINVAL);
	if(unlikely(end>VIRT_USER_END||end<=start))RET(EINVAL);
	if(unlikely(!mm_arch_user_range_valid(start,end-start)))RET(EINVAL);
	if(unlikely(!(a=zalloc(sizeof(vm_area)))))RET(ENOMEM);
	a->start=start;
	a->end=end;
	a->prot=prot;
	a->flags=flags;
	a->offset=offset;
	a->backing=backing?file_ref(backing):NULL;
	spinlock_lock(&mm->lock);
	if(mm->lock_future){
		error=future_lock_check_locked(mm,(end-start)/PAGE_SIZE);
		if(!error&&area_populatable(a)){
			a->flags|=VM_LOCKED;
			populate=!mm->lock_future_onfault;
		}
	}
	if(!error){
		mm_invalidation range={0};
		error=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_UNMAP);
		if(!error)error=unmap_areas_locked(mm,start,end,NULL,&released);
		if(!error)insert_area_locked(mm,a);
		if(!error)mm->map_generation++;
		mm_notify_end_locked(&range);
	}
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	if(error){
		if(a->backing)file_unref(a->backing);
		free(a);
	}else if(populate)(void)mm_populate_area(mm,start,end-start);
	return error;
}

int unmap_areas_locked(mm_struct*mm,uintn_t start,uintn_t end,vm_area**prepared,vm_area**released){
	list*l,*n;
	vm_area*tail;
	unmap_cache_areas_locked(mm,start,end,released);
	if((l=list_first(mm->areas)))do{
		n=list_next(l);
		container_val(a,l,vm_area,node);
		// no overlap at all
		if(a->end<=start)continue;
		if(a->start>=end)continue;
		if(a->start>=start&&a->end<=end){
			// entirely inside the range, drop it
			remove_area_locked(mm,a);
			retire_area_locked(mm,a,released);
			continue;
		}
		if(a->start<start&&a->end>end){
			/*
			* The range punches a hole in the middle, so the tail
			* becomes a region of its own and the original keeps
			* the head.
			*/
			if(prepared&&*prepared){
				tail=*prepared;
				*prepared=NULL;
			}else tail=alloc_area_locked();
			if(unlikely(!tail)){
				/*
				* Reporting success here would tell the caller
				* its memory was released when the region is
				* still completely intact.
				*/
				RET(ENOMEM);
			}
			tail->start=end;
			tail->end=a->end;
			tail->prot=a->prot;
			tail->flags=a->flags;
			tail->backing=a->backing?file_ref(a->backing):NULL;
			tail->mempolicy=mempolicy_ref(a->mempolicy);
			tail->pinned=mm_pinned_ref(a->pinned);
			tail->offset=a->offset+(off_t)(end-a->start);
			// release only the pages the hole covers
			{
				vm_area hole=*a;
				hole.start=start,hole.end=end;
				unmap_area_pages(mm,&hole);
			}
			mm_area_resize_locked(mm,a,a->start,start);
			insert_area_locked(mm,tail);
			continue;
		}
		// overlaps one end, trim it back
		{
			vm_area cut=*a;
			if(a->start<start)cut.start=start,cut.end=a->end;
			else cut.start=a->start,cut.end=end;
			unmap_area_pages(mm,&cut);
		}
		if(a->start<start)mm_area_resize_locked(mm,a,a->start,start);
		else{
			a->offset+=(off_t)(end-a->start);
			mm_area_resize_locked(mm,a,end,a->end);
		}
	}while((l=n));
	return 0;
}

int mm_unmap_area(mm_struct*mm,uintn_t start,size_t len){
	uintn_t end;
	vm_area*released=NULL;
	int r;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	if(len>UINTN_MAX-start-(PAGE_SIZE-1))RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	spinlock_lock(&mm->lock);
	mm_invalidation range={0};
	r=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_UNMAP);
	if(!r)r=unmap_areas_locked(mm,start,end,NULL,&released);
	if(!r)mm->map_generation++;
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	return r;
}

#ifdef CONFIG_MM_SELFTEST
static volatile int mm_revoke_cred_test_error;

void mm_revoke_cred_test_set_error(int error){
	__atomic_store_n(&mm_revoke_cred_test_error,error,__ATOMIC_RELEASE);
}
#endif

int mm_revoke_cred_mappings(mm_struct*mm){
	list*l;
	vm_area*released=NULL;
	int r=0;
	if(unlikely(!mm))RET(EINVAL);
#ifdef CONFIG_MM_SELFTEST
	if((r=__atomic_load_n(&mm_revoke_cred_test_error,__ATOMIC_ACQUIRE)))return r;
#endif
	spinlock_lock(&mm->cred_lock);
	spinlock_lock(&mm->lock);
	l=list_first(mm->areas);
	while(l){
		list*next=list_next(l);
		vm_area*anon;
		uintn_t start,end;
		uint32_t prot;
		mm_invalidation range={0};
		container_val(a,l,vm_area,node);
		if(!has_bit(a->flags,VM_CRED_REVOKE)){
			l=next;
			continue;
		}
		start=a->start;
		end=a->end;
		prot=a->prot&VM_READ;
		if(!(anon=alloc_area_locked())){
			/* No replacement, but the old contents must not stay readable. */
			if((r=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_UNMAP)))break;
			r=unmap_areas_locked(mm,start,end,NULL,&released);
			if(!r)mm->map_generation++;
			mm_notify_end_locked(&range);
			if(r)break;
			l=next;
			continue;
		}
		if((r=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_UNMAP))){
			free(anon);
			break;
		}
		r=unmap_areas_locked(mm,start,end,NULL,&released);
		if(!r){
			anon->start=start;
			anon->end=end;
			anon->prot=prot;
			anon->flags=VM_ANON|VM_PRIVATE|VM_NOWRITE;
			insert_area_locked(mm,anon);
			mm->map_generation++;
		}else{
			free(anon);
		}
		mm_notify_end_locked(&range);
		if(r)break;
		l=next;
	}
	spinlock_unlock(&mm->lock);
	spinlock_unlock(&mm->cred_lock);
	release_deferred_areas(released);
	return r;
}

int mm_discard_area(mm_struct*mm,uintn_t start,size_t len){
	list*l;
	uintn_t end,cursor;
	int r=0;
	mm_invalidation range={0};
	if(unlikely(!mm||!len||start%PAGE_SIZE||len>UINTN_MAX-start))RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	spinlock_lock(&mm->lock);
	if((r=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_UNMAP)))goto done;
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(a->end<=start)continue;
		if(a->start>=end)break;
		/* Shared mappings retain their storage and dirty pages. */
		if(has_bit(a->flags,VM_SHARED))continue;
		cursor=MAX(a->start,start);
		while(cursor<MIN(a->end,end)){
			vm_area cut=*a;
			cut.start=cursor;
			cut.end=MIN(a->end,end);
			unmap_area_pages(mm,&cut);
			cursor=cut.end;
		}
	}while((l=list_next(l)));
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	return r;
}

int mm_lock_area(
	mm_struct*mm,uintn_t start,size_t len,bool lock,bool populate
){
	uintn_t end,cursor;
	vm_area*a;
	int r=0;
	if(unlikely(!mm||!len||start%PAGE_SIZE||len>UINTN_MAX-start))RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end>VIRT_USER_END))RET(ENOMEM);
	spinlock_lock(&mm->lock);
#ifdef CONFIG_MM_SELFTEST
	mm->lock_validation_steps=0;
#endif
	for(cursor=start;cursor<end;cursor=a->end){
#ifdef CONFIG_MM_SELFTEST
		mm->lock_validation_steps++;
#endif
		if(!(a=find_area_locked(mm,cursor))||a->start>cursor){
			r=ENOMEM;
			break;
		}
	}
	if(!r){
		a=find_area_locked(mm,start);
		if(!a)r=ENOMEM;
		else if((r=split_area_locked(mm,a,start))==0){
			a=find_area_locked(mm,end-1);
			if(!a)r=ENOMEM;
			else r=split_area_locked(mm,a,end);
		}
	}
	if(!r)for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(a->end<=start||a->start>=end)continue;
		if(lock){
			if(area_populatable(a))
				mm_area_flags_locked(mm,a,a->flags|VM_LOCKED);
		}else mm_area_flags_locked(mm,a,a->flags&~VM_LOCKED);
	}
	spinlock_unlock(&mm->lock);
	if(r||!lock||!populate)return r;
	for(cursor=start;cursor<end;cursor+=PAGE_SIZE){
		bool populate_page;
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,cursor);
		mm_vma_test_note_area_access(mm);
		if(unlikely(!a)){
			spinlock_unlock(&mm->lock);
			RET(ENOMEM);
		}
		populate_page=area_populatable(a);
		if(populate_page&&!area_accessible(a)){
			spinlock_unlock(&mm->lock);
			RET(ENOMEM);
		}
		spinlock_unlock(&mm->lock);
		if(!populate_page)continue;
		if((r=mm_populate_user(mm,cursor))!=0)return r;
	}
	return 0;
}

int mm_populate_area(mm_struct*mm,uintn_t start,size_t len){
	uintn_t end,cursor;
	vm_area*a;
	int r=0;
	if(unlikely(!mm||!len||start%PAGE_SIZE||len>UINTN_MAX-start))RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end>VIRT_USER_END))RET(ENOMEM);
	for(cursor=start;cursor<end;cursor+=PAGE_SIZE){
		bool populate_page;
		spinlock_lock(&mm->lock);
		a=find_area_locked(mm,cursor);
		mm_vma_test_note_area_access(mm);
		if(unlikely(!a)){
			spinlock_unlock(&mm->lock);
			RET(ENOMEM);
		}
		populate_page=area_populatable(a)&&area_accessible(a);
		spinlock_unlock(&mm->lock);
		if(!populate_page)RET(EINVAL);
		if((r=mm_populate_user(mm,cursor))!=0)return r;
	}
	return 0;
}

int mm_lock_all(
	mm_struct*mm,bool current,bool future,bool lock,bool onfault
){
	list*l;
	uintn_t cursor,start,end;
	if(unlikely(!mm))return EINVAL;
	spinlock_lock(&mm->lock);
	mm->lock_future=future;
	mm->lock_future_onfault=future&&onfault;
	if(current&&(l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(lock){
			if(area_populatable(a))
				mm_area_flags_locked(mm,a,a->flags|VM_LOCKED);
		}else mm_area_flags_locked(mm,a,a->flags&~VM_LOCKED);
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	if(!current||!lock||onfault)return 0;
	for(cursor=VIRT_USER_START;;cursor=end){
		start=end=0;
		spinlock_lock(&mm->lock);
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
			if(a->end<=cursor)continue;
			start=a->start,end=a->end;
			break;
		}while((l=list_next(l)));
		spinlock_unlock(&mm->lock);
		if(!end)break;
		for(;start<end;start+=PAGE_SIZE){
			bool populate_page;
			uintn_t area_end;
			spinlock_lock(&mm->lock);
			vm_area*cur=find_area_locked(mm,start);
			mm_vma_test_note_area_access(mm);
			if(!cur||cur->start>start){
				spinlock_unlock(&mm->lock);
				RET(ENOMEM);
			}
			populate_page=area_populatable(cur)&&area_accessible(cur);
			area_end=cur->end;
			spinlock_unlock(&mm->lock);
			if(!populate_page){
				start=MIN(area_end,end)-PAGE_SIZE;
				continue;
			}
			(void)mm_populate_user(mm,start);
		}
	}
	return 0;
}

int mm_mincore_pages(
	mm_struct*mm,uintn_t start,size_t len,unsigned char*vec
){
	uintn_t end,cursor;
	uint8_t lvl;
	table_desc*d;
	size_t i=0;
	if(unlikely(!mm||!vec||!len||start%PAGE_SIZE||len>UINTN_MAX-start))
		RET(EINVAL);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end>VIRT_USER_END))RET(ENOMEM);
	spinlock_lock(&mm->lock);
	for(cursor=start;cursor<end;cursor+=PAGE_SIZE,i++){
		if(!find_area_locked(mm,cursor)){
			spinlock_unlock(&mm->lock);
			RET(ENOMEM);
		}
		d=mmu_lookup_map_in(mm->root,cursor,&lvl);
		vec[i]=(table_desc_present(d)&&lvl==MMU_LAST_LEVEL)?1:0;
	}
	spinlock_unlock(&mm->lock);
	return 0;
}

int mm_unmap_pinned(mm_struct*mm,uintn_t address,size_t size){
	vm_area*prepared=NULL,*a;
	vm_area*released=NULL;
	uintn_t cursor=address,end;
	int r=0;
	mm_invalidation range={0};
	if(!mm||!size||(address|size)%PAGE_SIZE||size>UINTN_MAX-address)return EINVAL;
	end=address+size;
	spinlock_lock(&mm->lock);
	while(cursor<end){
		a=find_area_locked(mm,cursor);
		if(!a||!has_bit(a->flags,VM_PINNED)){
			r=ENOENT;
			goto done;
		}
		for(uintn_t va=cursor;va<MIN(a->end,end);va+=PAGE_SIZE){
			uint8_t level=0;
			table_desc*descriptor=mmu_lookup_map_in(mm->root,va,&level);
			uintn_t physical=mm_pinned_phys_at(a->pinned,a->offset+va-a->start);
			if(!table_desc_present(descriptor)||level!=MMU_LAST_LEVEL||ADDR_FROM_PAGE(descriptor->page)!=physical){
				r=EFAULT;
				goto done;
			}
		}
		if(a->start<address&&a->end>end){
			if(!(prepared=alloc_area_locked())){
				r=ENOMEM;
				goto done;
			}
		}
		cursor=MIN(a->end,end);
	}
	r=mm_notify_begin_locked(mm,&range,address,end,MM_INVALIDATE_UNMAP);
	if(!r)r=unmap_areas_locked(mm,address,end,&prepared,&released);
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	free(prepared);
	return r;
}

/*
 * Install a page supplied directly by a file mapping. The file keeps its
 * original reference; the user mapping takes one more and unmap_area_pages()
 * drops it. This is used only for MAP_SHARED, so private mappings retain the
 * ordinary copy/COW behavior.
 */
static bool shared_page_present_locked(mm_struct*mm,uintn_t va){
	uint8_t level=0;
	table_desc*entry=mmu_lookup_map_in(mm->root,round_down(va,PAGE_SIZE),&level);
	return table_desc_present(entry)&&level==MMU_LAST_LEVEL&&mmu_leaf_user(entry);
}

int populate_shared_file_page_locked(
	mm_struct*mm,vm_area*a,uintn_t va
){
	file_flag access;
	uintptr_t source=0;
	uintn_t phys;
	size_t length,backing_size;
	off_t offset;
	page*p=NULL,*held=NULL;
	file*backing;
	uintn_t area_start,area_end;
	off_t area_offset;
	uint32_t area_prot,area_flags;
	int r;
	if(unlikely(!mm||!a||!a->backing||!has_bit(a->flags,VM_SHARED)))
		RET(ENOTSUP);
	if(a->backing->ops&&a->backing->ops->check_map_access&&
		(r=a->backing->ops->check_map_access(a->backing,mm,a->prot)))return r;
	backing=file_ref(a->backing);
	area_start=a->start,area_end=a->end,area_offset=a->offset;
	area_prot=a->prot,area_flags=a->flags;
	offset=area_offset+(off_t)(va-area_start);
	length=MIN(PAGE_SIZE,(size_t)(area_end-va));
	struct address_space*m=vma_file_mapping(a);
	if(m){
		backing_size=__atomic_load_n(&m->size,__ATOMIC_ACQUIRE);
		if(unlikely(offset<0||(size_t)offset>=backing_size)){
			r=ENXIO;
			goto put_file;
		}
		length=MIN(length,backing_size-(size_t)offset);
	}
	access=has_bit(area_prot,VM_WRITE)?FILE_WRITE:FILE_READ;
	if(has_bit(area_prot,VM_EXEC)&&
		file_mapping_policy(backing,FILE_EXEC)!=0){
		r=EACCES;
		goto put_file;
	}
	spinlock_unlock(&mm->lock);
	r=file_map_ref(backing,&source,offset,length,access,&held);
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,va);
	if(!a||a->backing!=backing||a->start!=area_start||a->end!=area_end||
		a->offset!=area_offset||a->prot!=area_prot||a->flags!=area_flags){
		r=EAGAIN;
		goto put_file_unlocked;
	}
	if(shared_page_present_locked(mm,va)){r=0;goto put_file;}
	if(r)goto put_file;
	p=held;
	if(unlikely(!source||(source%PAGE_SIZE)!=0)){
		r=ENOTSUP;
		goto put;
	}
	phys=mm_virt_to_phys((uintn_t)source);
	if(unlikely(phys==UINTN_MAX||(phys%PAGE_SIZE)!=0)){
		r=ENOTSUP;
		goto put;
	}
	if(p){
		if(unlikely(page_to_phys(p)!=phys)){
			r=EFAULT;
			goto put;
		}
	}else if(file_mapping_external(backing)){
		a->flags|=VM_PFNMAP;
	}else{
		p=phys_to_page(phys);
		if(p){
			if(unlikely(page_ref_inc(p)<=1)){
				p=NULL;
				r=EFAULT;
				goto put;
			}
		}else a->flags|=VM_PFNMAP;
	}
	if(unlikely(p&&has_bit(a->flags,VM_PFNMAP))){
		r=EFAULT;
		goto put;
	}
	// the file's page was written through the D-cache, and may be run from here on
	if(p&&has_bit(a->prot,VM_EXEC))cache_inv_ins((void*)source,PAGE_SIZE);
	r=mmu_map_virt_to_phy(
		mm->root,va,phys,PAGE_SIZE,
		prot_to_type(a->prot),direct_file_map_flags(a,a->prot)
	);
	if(unlikely(r!=0))goto put;
	arch_flush_tlb_after_map(va);
	/* A direct file page remains shared with its kernel/file owner. */
	page_owner_set(p,NULL,0);
	mm_mapped_pages_add_page(mm,a,p);
	/* The PTE now owns the reference acquired for this mapping. */
	p=NULL;
	r=0;
	put:
	if(p&&page_ref_dec(p)==0)free_page(p);
	file_unref(backing);
	return r;
	put_file:
	if(held&&page_ref_dec(held)==0)free_page(held);
	file_unref(backing);
	return r;
	put_file_unlocked:
	if(held&&page_ref_dec(held)==0)free_page(held);
	spinlock_unlock(&mm->lock);
	file_unref(backing);
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,va);
	if(!a||a->backing!=backing||a->start!=area_start||a->end!=area_end||
		a->offset!=area_offset||a->prot!=area_prot||a->flags!=area_flags)
		r=EAGAIN;
	return r;
}

static size_t invalidate_file_mappings(
	mm_file_mapping_match_fn match,mm_file_mapping_area_match_fn area_match,
	const void*data,bool shared,uint64_t offset
){
	mm_struct*mm=NULL,*next=NULL;
	list*l;
	size_t invalidated=0;
	if(unlikely(!match))return 0;
	spinlock_lock(&mm_registry_lock);
	mm=mm_registry_get_from_locked(list_first(mm_registry));
	spinlock_unlock(&mm_registry_lock);
	while(mm){
		bool changed=false;
		spinlock_lock(&mm_registry_lock);
		next=mm_registry_get_from_locked(list_next(&mm->registry));
		spinlock_unlock(&mm_registry_lock);
		spinlock_lock(&mm->lock);
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
			if(!a->backing||has_bit(a->flags,VM_SHARED)!=shared||!match(a->backing,data))continue;
			if(area_match&&!area_match(a->backing,a,data))continue;
			uintn_t start=a->start;
			if(!shared){
				if(a->offset<0)continue;
				uint64_t file_offset=a->offset;
				if(offset>=file_offset){
					if(offset-file_offset>=a->end-a->start)continue;
					start+=offset-file_offset;
				}
			}
			mm_invalidation range={0};
			/* File storage cannot stay referenced by a stale PTE. */
			(void)mm_notify_begin_locked(mm,&range,start,a->end,MM_INVALIDATE_FILE);
			vm_area cut=*a;
			cut.start=start;
			unmap_area_pages(mm,&cut);
			a->flags&=~VM_PFNMAP;
			mm_notify_end_locked(&range);
			invalidated++,changed=true;
		}while((l=list_next(l)));
		spinlock_unlock(&mm->lock);
		if(changed)arch_flush_tlb_all();
		mm_unref(mm);
		mm=next;
	}
	return invalidated;
}

size_t mm_invalidate_file_mappings(mm_file_mapping_match_fn match,const void*data){
	return invalidate_file_mappings(match,NULL,data,true,0);
}

size_t mm_invalidate_file_mappings_if(
	mm_file_mapping_match_fn match,mm_file_mapping_area_match_fn area_match,
	const void*data
){
	return invalidate_file_mappings(match,area_match,data,true,0);
}

size_t mm_invalidate_private_file_mappings_after(mm_file_mapping_match_fn match,const void*data,uint64_t offset){
	if(offset%PAGE_SIZE)return 0;
	return invalidate_file_mappings(match,NULL,data,false,offset);
}

size_t mm_invalidate_private_file_mappings_after_if(
	mm_file_mapping_match_fn match,mm_file_mapping_area_match_fn area_match,
	const void*data,uint64_t offset
){
	if(offset%PAGE_SIZE)return 0;
	return invalidate_file_mappings(match,area_match,data,false,offset);
}
