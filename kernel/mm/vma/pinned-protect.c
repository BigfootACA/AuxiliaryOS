/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pinned-protect-private.h"

void mm_pinned_split_locked(mm_struct*mm,vm_area*area,uintn_t boundary,vm_area*tail){
	*tail=*area;
	tail->node=(list){0};
	tail->start=boundary;
	tail->offset+=boundary-area->start;
	tail->pinned=mm_pinned_ref(area->pinned);
	tail->backing=area->backing?file_ref(area->backing):NULL;
	tail->mempolicy=mempolicy_ref(area->mempolicy);
	mm_area_resize_locked(mm,area,area->start,boundary);
	insert_area_locked(mm,tail);
}

int mm_pinned_remap_locked(mm_struct*mm,vm_area*area,uintn_t end,uint32_t prot){
	for(uintn_t address=area->start;address<MIN(end,area->end);address+=PAGE_SIZE){
		uintn_t physical=mm_pinned_phys_at(area->pinned,area->offset+address-area->start);
		int error=mmu_map_virt_to_phy(mm->root,address,physical,PAGE_SIZE,prot_to_type(prot),prot_to_flags(prot));
		if(error)return error;
		arch_flush_tlb_after_map(address);
	}
	return 0;
}

void mm_pinned_merge_locked(mm_struct*mm,vm_area**released){
	for(list*node=list_first(mm->areas);node;){
		vm_area*area=container_of(node,vm_area,node);
		list*next=list_next(node);
		if(!next)break;
		vm_area*tail=container_of(next,vm_area,node);
		if(
			area->end!=tail->start||area->flags!=tail->flags||!(area->flags&VM_PINNED)||area->flags&VM_PINNED_CACHE||
			area->prot!=tail->prot||area->pinned!=tail->pinned||
			area->mempolicy!=tail->mempolicy||area->backing||tail->backing||
			area->offset+(off_t)(area->end-area->start)!=tail->offset
		){
			node=next;
			continue;
		}
		remove_area_locked(mm,tail);
		mm_area_resize_locked(mm,area,area->start,tail->end);
		/* Pinned, policy and page releases can wait for their last reference. */
		defer_area_release_locked(tail,released);
	}
}

#ifdef CONFIG_MM_SELFTEST
int mm_pinned_merge_test_locked(mm_struct*mm,mm_pinned_region*region,uintn_t base){
	vm_area*first,*tail;
	vm_area*released=NULL;
	if(!mm||!region||base%PAGE_SIZE)return EINVAL;
	if(!(first=alloc_area_locked()))return ENOMEM;
	if(!(tail=alloc_area_locked())){
		free(first);
		return ENOMEM;
	}
	*first=(vm_area){
		.start=base,.end=base+PAGE_SIZE,.prot=VM_READ,
		.flags=VM_SHARED|VM_PINNED,.pinned=region,
	};
	*tail=(vm_area){
		.start=base+PAGE_SIZE,.end=base+2*PAGE_SIZE,.prot=VM_READ,
		.flags=VM_SHARED|VM_PINNED,.offset=PAGE_SIZE,.pinned=region,
	};
	spinlock_lock(&mm->lock);
	insert_area_locked(mm,first);
	insert_area_locked(mm,tail);
	mm_pinned_merge_locked(mm,&released);
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	return 0;
}
#endif

static int protect(mm_struct*mm,uintn_t address,size_t size,uint32_t set,uint32_t clear,bool masked,bool*result){
	vm_area*prepared[2]={0};
	uintn_t cursor=address,end;
	int error=0;
	unsigned splits=0;
	bool changed=false;
	mm_invalidation range={0};
	vm_area*released=NULL;
	if(result)*result=false;
	if(!mm||!size||(address|size)%PAGE_SIZE||size>UINTN_MAX-address||(set|clear)&~(VM_READ|VM_WRITE|VM_EXEC)||set&clear)return EINVAL;
	end=address+size;
	spinlock_lock(&mm->lock);
	while(cursor<end){
		vm_area*area=mm_find_area_locked(mm,cursor);
		if(!area||!area->pinned||!(area->flags&VM_PINNED)||area->flags&VM_PINNED_CACHE){
			error=ENOENT;
			goto done;
		}
		uint32_t prot=(area->prot|set)&~clear;
		if((area->flags&VM_NOWRITE)&&(prot&VM_WRITE)){
			error=EACCES;
			goto done;
		}
		if(masked&&!(prot&VM_READ)&&(prot&(VM_WRITE|VM_EXEC))){
			error=ENOTSUP;
			goto done;
		}
		for(uintn_t va=cursor;va<MIN(end,area->end);va+=PAGE_SIZE){
			uint8_t level=0;
			table_desc*entry=mmu_lookup_map_in(mm->root,va,&level);
			uintn_t physical=mm_pinned_phys_at(area->pinned,area->offset+va-area->start);
			if(!table_desc_present(entry)||level!=MMU_LAST_LEVEL||ADDR_FROM_PAGE(entry->page)!=physical){
				error=EFAULT;
				goto done;
			}
		}
		if(area->start<address)splits++;
		if(area->end>end)splits++;
		if(area->prot!=prot)changed=true;
		cursor=MIN(end,area->end);
	}
	if(!changed)goto done;
	for(unsigned i=0;i<splits;i++)if(!(prepared[i]=alloc_area_locked())){
		error=ENOMEM;
		goto done;
	}
	if((error=mm_notify_begin_locked(mm,&range,address,end,MM_INVALIDATE_PROTECT)))goto done;
	unsigned used=0;
	vm_area*first=mm_find_area_locked(mm,address);
	if(first->start<address){
		mm_pinned_split_locked(mm,first,address,prepared[used]);
		first=prepared[used];
		prepared[used++]=NULL;
	}
	vm_area*last=mm_find_area_locked(mm,end-1);
	if(last->end>end){
		mm_pinned_split_locked(mm,last,end,prepared[used]);
		prepared[used++]=NULL;
	}
	for(list*l=&first->node;l;l=list_next(l)){
		vm_area*area=container_of(l,vm_area,node);
		if(area->start>=end)break;
		if((error=mm_pinned_remap_locked(mm,area,end,(area->prot|set)&~clear)))break;
	}
	if(error){
		for(list*l=&first->node;l;l=list_next(l)){
			vm_area*area=container_of(l,vm_area,node);
			if(area->start>=end)break;
			(void)mm_pinned_remap_locked(mm,area,end,area->prot);
		}
	}else for(list*l=&first->node;l;l=list_next(l)){
		vm_area*area=container_of(l,vm_area,node);
		if(area->start>=end)break;
		mm_area_unaccount_locked(mm,area);
		area->prot=(area->prot|set)&~clear;
		mm_area_account_locked(mm,area);
	}
	mm_pinned_merge_locked(mm,&released);
	if(!error&&result)*result=true;
done:
	mm_notify_end_locked(&range);
	spinlock_unlock(&mm->lock);
	release_deferred_areas(released);
	for(unsigned i=0;i<ARRAY_SIZE(prepared);i++)free(prepared[i]);
	return error;
}

int mm_protect_pinned(mm_struct*mm,uintn_t address,size_t size,uint32_t prot){
	if(prot&~(VM_READ|VM_WRITE|VM_EXEC))return EINVAL;
	return protect(mm,address,size,prot,(VM_READ|VM_WRITE|VM_EXEC)&~prot,false,NULL);
}

int mm_update_pinned_protection(mm_struct*mm,uintn_t address,size_t size,uint32_t set,uint32_t clear,bool*changed){
	return protect(mm,address,size,set,clear,true,changed);
}

int mm_get_pinned_protection(mm_struct*mm,uintn_t address,size_t size,uint32_t*prot){
	if(!mm||!size||!prot||size>UINTN_MAX-address)return EINVAL;
	uintn_t end=address+size,cursor=address;
	uint32_t rights=0;
	int error=0;
	bool found=false,mixed=false;
	spinlock_lock(&mm->lock);
	while(cursor<end){
		vm_area*area=mm_find_area_locked(mm,cursor);
		if(!area||!area->pinned||!(area->flags&VM_PINNED)||area->flags&VM_PINNED_CACHE){
			error=ENOENT;
			break;
		}
		if(found&&rights!=area->prot)mixed=true;
		rights=area->prot;
		found=true;
		cursor=MIN(end,area->end);
	}
	if(!error&&mixed)error=EXDEV;
	if(!error)*prot=rights;
	spinlock_unlock(&mm->lock);
	return error;
}
