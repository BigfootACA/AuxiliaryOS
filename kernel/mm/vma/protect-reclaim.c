#define TAG "vma"
#include"vma-private.h"

/*
 * Cut a region in two at addr, mm->lock must be held. The original keeps the
 * head and a new region takes the tail; between them they describe exactly
 * what the one region described before, so no mapping changes.
 */
static int split_area_locked(mm_struct*mm,vm_area*a,uintn_t addr){
	vm_area*tail;
	if(addr<=a->start||addr>=a->end)return 0;
	if(unlikely(!(tail=alloc_area_locked())))return ENOMEM;
	tail->start=addr;
	tail->end=a->end;
	tail->prot=a->prot;
	tail->flags=a->flags;
	tail->backing=a->backing?file_ref(a->backing):NULL;
	tail->pinned=mm_pinned_ref(a->pinned);
	tail->offset=a->offset+(off_t)(addr-a->start);
	a->end=addr;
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
	bool found=false;
	if(unlikely(!mm||len==0))RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	if(unlikely(end<=start))RET(EINVAL);
	spinlock_lock(&mm->lock);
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
		a->prot=prot;
		// re-map whatever is already backed with the new permissions
		for(va=a->start;va<a->end;va+=PAGE_SIZE){
			if(!(d=mmu_lookup_map_in(mm->root,va,&lvl)))continue;
			if(!d->valid||lvl!=3)continue;
			phys=ADDR_FROM_PAGE(d->page);
			p=phys_to_page(phys);
			if(!p&&!has_bit(a->flags,VM_PFNMAP))continue;
			mmu_map_virt_to_phy(
				mm->root,va,p?page_to_phys(p):phys,PAGE_SIZE,
				prot_to_type(prot),
				// a shared page stays read only whatever was asked for
				has_bit(a->flags,VM_COW)?
					prot_to_ro_flags(prot):
					direct_file_map_flags(a,prot)
			);
			arm_inv_tlb_page_el1(va);
		}
	}while((l=n));
	spinlock_unlock(&mm->lock);
	if(unlikely(r!=0))RET(r);
	/*
	* Linux reports ENOMEM when the range is not mapped at all. Returning
	* success used to tell a process its protection had been changed on
	* memory that does not exist.
	*/
	if(unlikely(!found))RET(ENOMEM);
	return 0;
}

// move every backed page of a range to a new address, dropping the old one
static void move_pages(mm_struct*mm,vm_area*a,uintn_t from,uintn_t to,size_t len){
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
	if(has_bit(a->flags,VM_PFNMAP))return;
	for(off=0;off<len;off+=PAGE_SIZE){
		if(!(d=mmu_lookup_map_in(mm->root,from+off,&lvl))||!d->valid||lvl!=3){
			mm_swap_move(mm,from+off,to+off);
			continue;
		}
		if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
		/* The destination mapping owns a reference before it becomes visible. */
		if(unlikely(page_ref_inc(p)<=1))continue;
		if(mmu_map_virt_to_phy(
			mm->root,to+off,page_to_phys(p),PAGE_SIZE,
			prot_to_type(a->prot),
			cow?prot_to_ro_flags(a->prot):prot_to_flags(a->prot)
		)!=0){
			page_ref_dec(p);
			continue;
		}
		/* Drop the source reference only after its PTE is really gone. */
		if(mmu_unmap_virt(mm->root,from+off,PAGE_SIZE)==0)
			page_ref_dec(p);
		{
			mm_struct*owner=NULL;
			uintn_t owner_va=0;
			if(page_owner_read(p,&owner,&owner_va)&&owner==mm&&owner_va==from+off)
				page_owner_set(p,mm,to+off);
		}
		arm_inv_tlb_page_el1(from+off);
		arm_inv_tlb_page_el1(to+off);
	}
}

uintn_t mm_remap_area(
	mm_struct*mm,
	uintn_t old_addr,size_t old_len,
	size_t new_len,bool may_move
){
	vm_area*a,copy;
	uintn_t addr;
	if(unlikely(!mm||old_len==0||new_len==0))return 0;
	old_addr=round_down(old_addr,PAGE_SIZE);
	old_len=round_up(old_len,PAGE_SIZE);
	new_len=round_up(new_len,PAGE_SIZE);
	if(unlikely(!(a=mm_find_area(mm,old_addr))))return 0;
	// take a copy, the region can be split or freed under us below
	copy=*a;
	if(has_bit(copy.flags,VM_PINNED))return 0;
	// shrinking never has to move, just give the tail back
	if(new_len<=old_len){
		if(new_len<old_len)
			mm_unmap_area(mm,old_addr+new_len,old_len-new_len);
		return old_addr;
	}
	/*
	* Growing in place needs the *whole* new tail to be free. Probing a
	* single address was not enough: mm_map_area() starts by unmapping the
	* range it is about to claim, so a neighbour a little further up was
	* silently destroyed.
	*/
	if(mm_find_free_area(mm,old_addr+old_len,new_len-old_len)==old_addr+old_len){
		if(mm_map_area(
			mm,old_addr+old_len,new_len-old_len,
			copy.prot,copy.flags,copy.backing,
			copy.offset+(off_t)old_len
		)==0)return old_addr;
	}
	if(!may_move)return 0;
	// otherwise place it somewhere it fits and carry the pages across
	if(unlikely(!(addr=mm_find_free_area(mm,0,new_len))))return 0;
	if(unlikely(mm_map_area(
		mm,addr,new_len,copy.prot,copy.flags,copy.backing,copy.offset
	)!=0))return 0;
	if((a=mm_find_area(mm,old_addr)))move_pages(mm,a,old_addr,addr,old_len);
	mm_unmap_area(mm,old_addr,old_len);
	return addr;
}

static size_t reclaim_mm_locked(mm_struct*mm,size_t target,uint32_t modes){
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
			if(has_bit(a->flags,VM_PINNED))continue;
			if(mode==MM_RECLAIM_FILE){
				if(!a->backing||has_bit(a->prot,VM_WRITE)||has_bit(a->flags,VM_PFNMAP))continue;
			}else if(!has_bit(a->flags,VM_ANON)||has_bit(a->flags,VM_SHARED))continue;
			for(va=a->start;va<a->end&&reclaimed<target;va+=PAGE_SIZE){
				if(!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid||lvl!=3)continue;
				if(!(p=phys_to_page(ADDR_FROM_PAGE(d->page))))continue;
				if(page_ref_read(p)!=1)continue;
				if(mode==MM_RECLAIM_SWAP&&mm_swap_store(mm,va,page_to_virt(p))!=0)continue;
				if(mmu_unmap_virt(mm->root,va,PAGE_SIZE)!=0){
					if(mode==MM_RECLAIM_SWAP)mm_swap_discard(mm,va);
					continue;
				}
				arm_inv_tlb_page_el1(va);
				page_owner_clear(p,mm,va);
				if(page_ref_dec(p)==0)free_page(p);
				if(mm->mapped_pages>0)mm->mapped_pages--;
				if(mode==MM_RECLAIM_SWAP)mm->swapped_pages++;
				reclaimed++;
			}
		}while((l=list_next(l))&&reclaimed<target);
	}
	return reclaimed;
}

size_t mm_reclaim_address_space(mm_struct*mm,size_t target,uint32_t modes){
	size_t reclaimed;
	if(unlikely(!mm||!target))return 0;
	spinlock_lock(&mm->lock);
	reclaimed=reclaim_mm_locked(mm,target,modes);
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

int mm_migrate_user_page(mm_struct*mm,uintn_t addr){
	uint8_t lvl;
	table_desc*d;
	vm_area*a;
	page*old,*new;
	mm_struct*owner=NULL;
	uintn_t owner_va=0;
	uintn_t va=round_down(addr,PAGE_SIZE);
	int r;
	if(unlikely(!mm))RET(EINVAL);
	/* Active compaction makes the ordinary allocator avoid its target. */
	if(unlikely(!(new=alloc_pages_flags(0,MM_ALLOC_RESERVE|MM_ALLOC_MOVABLE))))RET(ENOMEM);
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,va);
	if(
		!a||has_bit(a->flags,VM_PINNED)||!(d=mmu_lookup_map_in(mm->root,va,&lvl))||!d->valid||lvl!=3||
		!(old=phys_to_page(ADDR_FROM_PAGE(d->page)))||!page_owner_read(old,&owner,&owner_va)||owner!=mm||owner_va!=va
	){
		spinlock_unlock(&mm->lock);
		free_page(new);
		RET(EAGAIN);
	}
	memcpy(page_to_virt(new),page_to_virt(old),PAGE_SIZE);
	r=mmu_map_virt_to_phy(
		mm->root,va,page_to_phys(new),PAGE_SIZE,
		prot_to_type(a->prot),has_bit(a->flags,VM_COW)?
			prot_to_ro_flags(a->prot):prot_to_flags(a->prot)
	);
	if(unlikely(r!=0)){
		spinlock_unlock(&mm->lock);
		free_page(new);
		RET(r);
	}
	page_owner_set(new,mm,va);
	page_owner_clear(old,mm,va);
	spinlock_unlock(&mm->lock);
	arm_inv_tlb_page_el1(va);
	if(page_ref_dec(old)==0)free_page(old);
	return 0;
}

static bool block_uses_mm(uintn_t start,unsigned order,mm_struct*mm){
	uintn_t i,count=UL(1)<<order;
	for(i=0;i<count;i++){
		mm_struct*owner=NULL;
		if(page_owner_read(pfn_to_page(start+i),&owner,NULL)&&owner==mm)
			return true;
	}
	return false;
}

static bool block_mm_is_pinned(
	uintn_t start,unsigned order,mm_struct**pins,size_t count
){
	uintn_t i,n=UL(1)<<order;
	size_t j;
	for(i=0;i<n;i++){
		mm_struct*owner=NULL;
		if(!page_owner_read(pfn_to_page(start+i),&owner,NULL))continue;
		for(j=0;j<count;j++)if(pins[j]==owner)break;
		if(j==count)return false;
	}
	return true;
}

page*mm_compact_alloc(unsigned order,uint32_t alloc_flags){
	task*tasks[128];
	mm_struct*pins[128];
	uintn_t start,end,count,i;
	size_t n,j,k,pin_count;
	page*out=NULL;
	bool isolated;
	if(unlikely(order==0||order>=MAX_ORDER))return NULL;
	if(!mm_page_watermark_ok(
		mm_page_free_count(),order,MM_WMARK_MIN,alloc_flags
	))return NULL;
	count=UL(1)<<order;
	start=round_up(mem_map_start_pfn,count);
	end=mem_map_end_pfn-count;
	for(;start<=end;start+=count){
		if(!mm_page_compact_candidate(start,order))continue;
		isolated=true;
		memzero(pins,sizeof(pins));
		pin_count=0;
		n=task_snapshot_get(tasks,ARRAYLEN(tasks));
		for(j=0;j<n;j++){
			if(!tasks[j]->mm||!block_uses_mm(start,order,tasks[j]->mm))
				continue;
			for(k=0;k<pin_count;k++)if(pins[k]==tasks[j]->mm)break;
			if(k<pin_count)continue;
			if(!(pins[pin_count]=task_mm_reclaim_begin(tasks[j])))break;
			pin_count++;
		}
		if(j<n||!block_mm_is_pinned(start,order,pins,pin_count))goto release;
		for(i=0;i<count;i++){
			page*p=pfn_to_page(start+i);
			mm_struct*owner=NULL;
			uintn_t owner_va=0;
			if(!page_owner_read(p,&owner,&owner_va))continue;
			for(k=0;k<pin_count;k++)if(pins[k]==owner)break;
			if(k==pin_count||mm_migrate_user_page(owner,owner_va)!=0)break;
		}
		if(i==count)out=mm_page_compact_finish(start,order);
		else mm_page_compact_abort();
		isolated=false;
		release:
		if(isolated)mm_page_compact_abort();
		for(j=0;j<pin_count;j++)task_mm_reclaim_end(pins[j]);
		for(j=0;j<n;j++)task_put(tasks[j]);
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
