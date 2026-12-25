#define TAG "vma"
#include"vma-private.h"
#include<kernel/mm/cache.h>

/*
 * Cut a region in two at addr, mm->lock must be held. The original keeps the
 * head and a new region takes the tail; between them they describe exactly
 * what the one region described before, so no mapping changes.
 */
int split_area_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	vm_area*tail;
	if(addr<=a->start||addr>=a->end)return 0;
	if(unlikely(!(tail=alloc_area_locked())))return ENOMEM;
	tail->start=addr;
	tail->end=a->end;
	tail->prot=a->prot;
	tail->flags=a->flags;
	tail->backing=a->backing?file_ref(a->backing):NULL;
	tail->pinned=mm_pinned_ref(a->pinned);
	tail->mempolicy=mempolicy_ref(a->mempolicy);
	tail->offset=a->offset+(off_t)(addr-a->start);
	mm_area_resize_locked(mm,a,a->start,addr);
	insert_area_locked(mm,tail);
	return 0;
}

int mm_protect_area(mm_struct*mm,uintn_t start,size_t len,uint32_t prot){
	list*l,*n;
	uintn_t va,end,phys;
	uint8_t lvl;
	table_desc*d;
	page*p;
	int r=0;
	bool found=false,gains_exec,gains_write;
	mm_invalidation range={0};
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end<=start))RET(EINVAL);
	spinlock_lock(&mm->lock);
	/* Check before splitting anything, so a refusal changes nothing. */
	if(prot&(VM_WRITE|VM_EXEC))for(l=list_first(mm->areas);l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(a->end<=start||a->start>=end)continue;
		if(((prot&VM_WRITE)&&(a->flags&VM_NOWRITE))||((prot&VM_EXEC)&&(a->flags&VM_NOEXEC))){
			spinlock_unlock(&mm->lock);
			RET(EACCES);
		}
		if(a->backing&&a->backing->ops&&a->backing->ops->check_map_access&&
			(r=a->backing->ops->check_map_access(a->backing,mm,prot)))goto finish;
	}
	if(prot&(VM_WRITE|VM_EXEC))for(l=list_first(mm->areas);l;l=list_next(l)){
		container_val(a,l,vm_area,node);
		if(a->end<=start||a->start>=end||!a->backing)continue;
		file_flag access=0;
		if(prot&VM_EXEC)access|=FILE_EXEC;
		if((prot&VM_WRITE)&&has_bit(a->flags,VM_SHARED))access|=FILE_WRITE;
		if(!access)continue;
		r=file_mapping_policy(a->backing,access);
		if(r){
			spinlock_unlock(&mm->lock);
			RET(r);
		}
	}
	if((r=mm_notify_begin_locked(mm,&range,start,end,MM_INVALIDATE_PROTECT)))goto finish;
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		n=list_next(l);
		if(a->end<=start||a->start>=end)continue;
		/*
		* Only the part the caller named changes. Without splitting,
		* protecting one page in the middle of a region silently
		* changed the protection of the whole region around it.
		*/
		if(a->start<start){
			if(unlikely((r=split_area_locked(mm,a,start))!=0))break;
			// carry on with the tail the split just created
			n=list_next(&a->node);
			continue;
		}
		if(a->end>end){
			if(unlikely((r=split_area_locked(mm,a,end))!=0))break;
			n=list_next(&a->node);
		}
		found=true;
		// what was written to a page while it could not be run has to reach the I-cache before it can be
		gains_exec=has_bit(prot,VM_EXEC)&&!has_bit(a->prot,VM_EXEC);
		gains_write=has_bit(prot,VM_WRITE)&&!has_bit(a->prot,VM_WRITE);
		mm_area_unaccount_locked(mm,a);
		a->prot=prot;
		mm_area_account_locked(mm,a);
		// re-map whatever is already backed with the new permissions
		for(va=a->start;va<a->end;va+=PAGE_SIZE){
			if(!(d=mmu_lookup_map_in(mm->root,va,&lvl)))continue;
			if(!table_desc_present(d)||lvl!=MMU_LAST_LEVEL)continue;
			phys=ADDR_FROM_PAGE(d->page);
			p=phys_to_page(phys);
			if(!p&&!has_bit(a->flags,VM_PFNMAP))continue;
			/*
			 * A non-COW private file mapping is installed writable, so
			 * track it as private dirty even while a transient read pin
			 * holds another frame reference.
			 */
			if(p&&gains_write&&a->backing&&has_bit(a->flags,VM_PRIVATE)&&
				!has_bit(a->flags,VM_COW)){
				mm_rss_class old_class=mm_rss_classify(a,p);
				p->flags|=PAGE_FLAG_PRIVATE_FILE_DIRTY;
				mm_rss_move(mm,old_class,mm_rss_classify(a,p));
			}
			if(p&&gains_exec)cache_inv_ins(page_to_virt(p),PAGE_SIZE);
			r=mmu_map_virt_to_phy(
				mm->root,va,p?page_to_phys(p):phys,PAGE_SIZE,
				prot_to_type(prot),
				// a shared page stays read only whatever was asked for
				has_bit(a->flags,VM_COW)?
					prot_to_ro_flags(prot):
					direct_file_map_flags(a,prot)
			);
			if(r)break;
			arch_flush_tlb_after_map(va);
		}
	}while((l=n));
finish:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	if(unlikely(r!=0))RET(r);
	/*
	* Linux reports ENOMEM when the range is not mapped at all. Returning
	* success used to tell a process its protection had been changed on
	* memory that does not exist.
	*/
	if(unlikely(!found))RET(ENOMEM);
	spinlock_lock(&mm->lock);
	mm->map_generation++;
	spinlock_unlock(&mm->lock);
	return 0;
}

/* Prepare every destination before removing any source. mm->lock is held;
 * a failed map can drop the new VMA without losing original user data. */
static int copy_page_mappings(mm_struct*mm,vm_area*a,uintn_t from,uintn_t to,size_t len){
	uintn_t off;
	uint8_t lvl;
	table_desc*d;
	page*p;
	/*
	* A page that is still shared copy-on-write has to stay read only at
	* its new address too, otherwise the first write there would land in
	* the page the other address space is still using without ever taking
	* a permission fault.
	*/
	bool cow=has_bit(a->flags,VM_COW);
	if(has_bit(a->flags,VM_PFNMAP))return 0;
	for(off=0;off<len;off+=PAGE_SIZE){
		if(!(d=mmu_lookup_map_in(mm->root,from+off,&lvl))||!table_desc_present(d)||lvl!=MMU_LAST_LEVEL){
			continue;
		}
		if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))return EFAULT;
		/* The destination mapping owns a reference before it becomes visible. */
		if(unlikely(page_ref_inc(p)<=1))return EFAULT;
		int error=mmu_map_virt_to_phy(
			mm->root,to+off,page_to_phys(p),PAGE_SIZE,
			prot_to_type(a->prot),
			cow?prot_to_ro_flags(a->prot):direct_file_map_flags(a,a->prot)
		);
		if(error){
			page_ref_dec(p);
			return error;
		}
		mm_mapped_pages_add_page(mm,a,p);
		arch_flush_tlb_after_map(to+off);
	}
	return 0;
}

uintn_t mm_remap_area(
	mm_struct*mm,
	uintn_t old_addr,size_t old_len,
	size_t new_len,bool may_move
){
	vm_area*a,*destination=NULL,*prepared=NULL;
	vm_area*released=NULL;
	uintn_t addr=0,old_end;
	mm_invalidation range={0};
	int error=0;
	if(unlikely(!mm||old_len==0||new_len==0))return 0;
	old_addr=round_down(old_addr,PAGE_SIZE);
	if(old_len>UINTN_MAX-old_addr-(PAGE_SIZE-1)||new_len>UINTN_MAX-old_addr-(PAGE_SIZE-1))return 0;
	old_len=round_up(old_len,PAGE_SIZE);
	new_len=round_up(new_len,PAGE_SIZE);
	old_end=old_addr+old_len;
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,old_addr);
	if(!a||(a->flags&VM_PINNED))goto done;
	// shrinking never has to move, just give the tail back
	if(new_len<=old_len){
		if(new_len<old_len){
			error=mm_notify_begin_locked(mm,&range,old_addr+new_len,old_end,MM_INVALIDATE_UNMAP);
			if(!error)error=unmap_areas_locked(mm,old_addr+new_len,old_end,NULL,&released);
		}
		if(!error)addr=old_addr;
		goto done;
	}
	/* Shrinking is a tail unmap and can cross protection-split VMAs.
	 * Growing/moving still needs one coherent source extent. */
	if(old_end>a->end||(a->flags&VM_NOEXPAND))goto done;
	if(find_free_area_locked(mm,old_end,new_len-old_len)==old_end){
		error=mm_notify_begin_locked(mm,&range,old_end,old_addr+new_len,MM_INVALIDATE_POPULATE);
		if(error)goto done;
		mm_area_resize_locked(mm,a,a->start,old_addr+new_len);
		addr=old_addr;
		goto done;
	}
	if(!may_move||!(addr=find_free_area_locked(mm,0,new_len)))goto done;
	destination=alloc_area_locked();
	if(!destination){
		addr=0;
		goto done;
	}
	if(a->start<old_addr&&a->end>old_end&&!(prepared=alloc_area_locked())){
		addr=0;
		goto done;
	}
	error=mm_notify_begin_locked(mm,&range,MIN(old_addr,addr),MAX(old_end,addr+new_len),MM_INVALIDATE_MOVE);
	if(error){
		addr=0;
		goto done;
	}
	destination->start=addr;
	destination->end=addr+new_len;
	destination->prot=a->prot;
	destination->flags=a->flags&~VM_PFNMAP;
	destination->backing=a->backing?file_ref(a->backing):NULL;
	destination->mempolicy=mempolicy_ref(a->mempolicy);
	destination->offset=a->offset+(off_t)(old_addr-a->start);
	insert_area_locked(mm,destination);
	destination=NULL;
	error=copy_page_mappings(mm,a,old_addr,addr,old_len);
	if(error){
		(void)unmap_areas_locked(mm,addr,addr+new_len,NULL,&released);
		addr=0;
		goto done;
	}
	for(size_t off=0;off<old_len;off+=PAGE_SIZE)mm_swap_move(mm,old_addr+off,addr+off);
	error=unmap_areas_locked(mm,old_addr,old_end,&prepared,&released);
	if(error){
		addr=0;
		goto done;
	}
	vm_area*target=find_area_locked(mm,addr);
	if(target&&!(target->flags&VM_SHARED))for(size_t off=0;off<old_len;off+=PAGE_SIZE){
		uint8_t level=0;
		table_desc*entry=mmu_lookup_map_in(mm->root,addr+off,&level);
		if(table_desc_present(entry)&&level==MMU_LAST_LEVEL)page_owner_set(phys_to_page(ADDR_FROM_PAGE(entry->page)),mm,addr+off);
	}
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	free(destination);
	free(prepared);
	return addr;
}

#ifdef CONFIG_MM_SELFTEST
static void(*reclaim_unmapped_test_hook)(page*p);

void mm_reclaim_test_set_unmapped_hook(void(*hook)(page*p)){
	reclaim_unmapped_test_hook=hook;
}
#endif

static size_t reclaim_mm_locked(
	mm_struct*mm,size_t target,uint32_t modes,cgroup*cg
){
	list*l;
	uintn_t va;
	uint8_t lvl;
	table_desc*d;
	page*p;
	size_t reclaimed=0;
	unsigned phase;
	for(phase=0;phase<2&&reclaimed<target;phase++){
		uint32_t mode=phase==0?MM_RECLAIM_FILE:MM_RECLAIM_SWAP;
		if(!has_bit(modes,mode))continue;
		if((l=list_first(mm->areas)))do{
			container_val(a,l,vm_area,node);
				if (a->flags & (VM_PINNED | VM_LOCKED))
					continue;
			if(mode==MM_RECLAIM_FILE){
				if(!a->backing||has_bit(a->prot,VM_WRITE)||has_bit(a->flags,VM_PFNMAP))continue;
			}else if(has_bit(a->flags,VM_SHARED))continue;
			for(va=a->start;va<a->end&&reclaimed<target;va+=PAGE_SIZE){
				if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!table_desc_present(d)||lvl!=MMU_LAST_LEVEL)continue;
				if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
				if(cg&&!cgroup_memory_page_in(p,cg))continue;
				int refs=page_ref_read(p);
				if(refs!=1&&!(mode==MM_RECLAIM_FILE&&refs==2&&
					cgroup_memory_file_reclaimable(p)))continue;
				if (mode == MM_RECLAIM_FILE &&
				    has_bit(p->flags, PAGE_FLAG_PRIVATE_FILE_DIRTY))
					continue;
				mm_invalidation range={0};
				if(mm_notify_begin_locked(mm,&range,va,va+PAGE_SIZE,MM_INVALIDATE_RECLAIM))continue;
				if(mode==MM_RECLAIM_SWAP){
					cgroup*origin=cgroup_memory_page_group(p);
					enum cgroup_memory_kind kind=cgroup_memory_page_kind(p);
					int swap_error=mm_swap_store_cgroup_kind(
						mm,va,page_to_virt(p),origin,kind
					);
					cgroup_put(origin);
					if(swap_error!=0){
					mm_notify_end_locked(&range);
					continue;
					}
				}
				if(mmu_unmap_virt(mm->root,va,PAGE_SIZE)!=0){
					if(mode==MM_RECLAIM_SWAP)mm_swap_discard(mm,va);
					mm_notify_end_locked(&range);
					continue;
				}
				arch_flush_tlb_page(va);
				page_owner_clear(p,mm,va);
				mm_mapped_pages_sub_area_page(mm,a,p);
#ifdef CONFIG_MM_SELFTEST
				if(reclaim_unmapped_test_hook)reclaim_unmapped_test_hook(p);
#endif
				/* The reference of the mapping keeps p what it is until the owner let go of it. */
				bool dropped=mode==MM_RECLAIM_FILE&&refs==2&&
					cgroup_memory_drop_file_cache(p,true);
				refs=page_ref_dec(p);
				if(dropped)refs=page_ref_dec(p);
				if(refs==0)free_page(p);
				if(mode==MM_RECLAIM_SWAP)mm->swapped_pages++;
				mm_notify_end_locked(&range);
				if(refs==0)reclaimed++;
			}
		}while((l=list_next(l))&&reclaimed<target);
	}
	return reclaimed;
}

size_t mm_reclaim_address_space(mm_struct*mm,size_t target,uint32_t modes){
	size_t reclaimed;
	if(unlikely(!mm||!target))return 0;
	spinlock_lock(&mm->lock);
	reclaimed=reclaim_mm_locked(mm,target,modes,NULL);
	spinlock_unlock(&mm->lock);
	return reclaimed;
}

size_t mm_reclaim_address_space_cgroup(
	mm_struct*mm,size_t target,uint32_t modes,cgroup*cg
){
	size_t reclaimed;
	if(unlikely(!mm||!target||!cg))return 0;
	spinlock_lock(&mm->lock);
	reclaimed=reclaim_mm_locked(mm,target,modes,cg);
	spinlock_unlock(&mm->lock);
	return reclaimed;
}

static size_t vma_shrinker_count(void*private){
	size_t total,available;
	(void)private;
	/* File mappings are unbounded; swap slots provide the anonymous bound. */
	total=mm_page_total_count();
	available=mm_swap_capacity()-mm_swap_used();
	return SIZE_MAX-total<available?SIZE_MAX:total+available;
}

static size_t vma_shrinker_scan(void*private,size_t target){
	task*tasks[128];
	mm_struct*mm;
	size_t i,n,reclaimed=0;
	unsigned phase;
	(void)private;
	n=task_snapshot_get(tasks,ARRAYLEN(tasks));
	for(phase=0;phase<2&&reclaimed<target;phase++){
		uint32_t mode=phase==0?MM_RECLAIM_FILE:MM_RECLAIM_SWAP;
		for(i=0;i<n&&reclaimed<target;i++){
			if(!(mm=task_mm_reclaim_begin(tasks[i])))continue;
			reclaimed+=mm_reclaim_address_space(mm,target-reclaimed,mode);
			task_mm_reclaim_end(mm);
		}
	}
	for(i=0;i<n;i++)task_put(tasks[i]);
	return reclaimed;
}

static mm_shrinker vma_shrinker={
	.name="user-vma",
	.count=vma_shrinker_count,
	.scan=vma_shrinker_scan,
};

static void vma_reclaim_init(void){
	int r=mm_shrinker_register(&vma_shrinker);
	if(r!=0)log_warn("register VMA shrinker failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(vma_reclaim_init);

page*mm_compact_alloc(unsigned order,uint32_t alloc_flags){
	uintn_t start,end,count;
	page*out=NULL;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	if(!mm_page_watermark_ok(
		mm_page_free_count(),order,MM_WMARK_MIN,alloc_flags
	))return NULL;
	count=UL(1)<<order;
	start=round_up(mem_map_start_pfn,count);
	end=mem_map_end_pfn-count;
	for(;start<=end;start+=count){
		if(!mm_page_compact_candidate(start,order))continue;
		if(!mm_compact_migrate_range(start,count))out=mm_page_compact_finish(start,order);
		else mm_page_compact_abort();
		if(out)return out;
	}
	return NULL;
}

void mm_dump(mm_struct*mm){
	list*l;
	size_t i,n=0;
	struct{
		uintn_t start;
		uintn_t end;
		uint32_t prot;
		uint32_t flags;
		bool file;
	}snap[16];
	if(unlikely(!mm))return;
	// snapshot before logging, the logger allocates
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(n>=ARRAYLEN(snap))break;
		snap[n].start=a->start;
		snap[n].end=a->end;
		snap[n].prot=a->prot;
		snap[n].flags=a->flags;
		snap[n].file=a->backing!=NULL;
		n++;
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	for(i=0;i<n;i++)log_verb(
		"0x%012"FMT_HN"-0x%012"FMT_HN" %c%c%c %s",
		snap[i].start,snap[i].end,
		has_bit(snap[i].prot,VM_READ)?'r':'-',
		has_bit(snap[i].prot,VM_WRITE)?'w':'-',
		has_bit(snap[i].prot,VM_EXEC)?'x':'-',
		snap[i].file?"file":(has_bit(snap[i].flags,VM_ANON)?"anon":"")
	);
	log_verb("%"FMT_S" regions, %"FMT_S" pages mapped",n,mm->mapped_pages);
}
