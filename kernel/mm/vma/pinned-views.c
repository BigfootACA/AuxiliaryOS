/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pinned-protect-private.h"
#include<kernel/mm/pinned-views.h>
#include<kernel/mm/inventory.h>

typedef struct view_plan{
	const mm_pinned_view*view;
	vm_area*prepared[2];
	vm_area*released;
	size_t mapped;
	bool changed;
}view_plan;

typedef struct view_mm{
	mm_struct*mm;
	uintn_t start;
	uintn_t end;
	bool changed;
	mm_invalidation invalidation;
	vm_area*released;
}view_mm;

static int validate_arguments(const mm_pinned_view*views,size_t count,mm_pinned_view_operation operation){
	if(operation!=MM_PINNED_VIEWS_MAP&&operation!=MM_PINNED_VIEWS_PROTECT&&operation!=MM_PINNED_VIEWS_UNMAP)return EINVAL;
	if(count&&!views)return EINVAL;
	if(count>SIZE_MAX/sizeof(view_plan)||count>SIZE_MAX/sizeof(view_mm))return EOVERFLOW;
	for(size_t i=0;i<count;i++){
		const mm_pinned_view*v=views+i;
		if(!v->mm||!v->size||(v->address|v->size)%PAGE_SIZE)return EINVAL;
		if(v->address<VIRT_USER_START||v->address>=VIRT_USER_END||v->size>VIRT_USER_END-v->address)return EINVAL;
		if(operation!=MM_PINNED_VIEWS_UNMAP&&v->prot&~(VM_READ|VM_WRITE|VM_EXEC))return EINVAL;
		if(operation==MM_PINNED_VIEWS_MAP){
			if(!v->memory||v->offset%PAGE_SIZE||v->offset>mm_pinned_size(v->memory))return EINVAL;
			if(v->size>mm_pinned_size(v->memory)-v->offset)return EINVAL;
		}
		for(size_t j=0;j<i;j++)if(views[j].mm==v->mm&&views[j].address<v->address+v->size&&v->address<views[j].address+views[j].size)
			return EINVAL;
	}
	return 0;
}

static int prepare_map(view_plan*plan){
	const mm_pinned_view*v=plan->view;
	for(list*l=list_first(v->mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start<v->address+v->size&&area->end>v->address)return EEXIST;
	}
	vm_area*area=alloc_area_locked();
	if(!area)return ENOMEM;
	area->start=v->address;
	area->end=v->address+v->size;
	area->offset=v->offset;
	area->prot=v->prot;
	area->flags=VM_SHARED|VM_PINNED;
	area->pinned=mm_pinned_ref(v->memory);
	plan->prepared[0]=area;
	plan->changed=true;
	return 0;
}

static int prepare_existing(view_plan*plan,mm_pinned_view_operation operation){
	const mm_pinned_view*v=plan->view;
	uintn_t end=v->address+v->size;
	unsigned splits=0;
	for(uintn_t cursor=v->address;cursor<end;){
		vm_area*area=mm_find_area_locked(v->mm,cursor);
		if(!area||!area->pinned||!(area->flags&VM_PINNED)||area->flags&VM_PINNED_CACHE)return ENOENT;
		for(uintn_t address=cursor;address<MIN(end,area->end);address+=PAGE_SIZE){
			uint8_t level=0;
			table_desc*entry=mmu_lookup_map_in(v->mm->root,address,&level);
			uintn_t physical=mm_pinned_phys_at(area->pinned,area->offset+address-area->start);
			if(!table_desc_present(entry)||level!=MMU_LAST_LEVEL||ADDR_FROM_PAGE(entry->page)!=physical)return EFAULT;
		}
		if(operation==MM_PINNED_VIEWS_PROTECT){
			if(area->start<v->address)splits++;
			if(area->end>end)splits++;
			if(area->prot!=v->prot)plan->changed=true;
		}else{
			if(area->start<v->address&&area->end>end)splits++;
			plan->changed=true;
		}
		cursor=MIN(end,area->end);
	}
	if(plan->changed)for(unsigned i=0;i<splits;i++)if(!(plan->prepared[i]=alloc_area_locked()))return ENOMEM;
	return 0;
}

static size_t collect_mms(view_plan*plans,size_t count,view_mm*mms){
	size_t total=0;
	for(size_t i=0;i<count;i++){
		const mm_pinned_view*v=plans[i].view;
		size_t position=0;
		while (position < total && mms[position].mm->id < v->mm->id)
			position++;
		if(position==total||mms[position].mm!=v->mm){
			for(size_t j=total;j>position;j--)mms[j]=mms[j-1];
			mms[position]=(view_mm){.mm=v->mm,.start=v->address,.end=v->address+v->size};
			total++;
		}else{
			mms[position].start=MIN(mms[position].start,v->address);
			mms[position].end=MAX(mms[position].end,v->address+v->size);
		}
	}
	return total;
}

#ifdef CONFIG_MM_SELFTEST
bool mm_pinned_views_test_lock_order(const mm_pinned_view *views, size_t count)
{
	view_plan plans[2] = {0};
	view_mm mms[2] = {0};
	size_t total;

	if (count > ARRAY_SIZE(plans) || (!views && count))
		return false;
	for (size_t i = 0; i < count; i++)
		plans[i].view = views + i;
	total = collect_mms(plans, count, mms);
	for (size_t i = 1; i < total; i++)
		if (mms[i - 1].mm->id >= mms[i].mm->id)
			return false;
	return true;
}
#endif

static void split_protection(view_plan*plan){
	const mm_pinned_view*v=plan->view;
	uintn_t end=v->address+v->size;
	unsigned used=0;
	vm_area*area=mm_find_area_locked(v->mm,v->address);
	if(area->start<v->address){
		mm_pinned_split_locked(v->mm,area,v->address,plan->prepared[used]);
		plan->prepared[used++]=NULL;
	}
	area=mm_find_area_locked(v->mm,end-1);
	if(area->end>end){
		mm_pinned_split_locked(v->mm,area,end,plan->prepared[used]);
		plan->prepared[used++]=NULL;
	}
}

static int remap_protection(view_plan*plan,bool restore){
	const mm_pinned_view*v=plan->view;
	vm_area*first=mm_find_area_locked(v->mm,v->address);
	for(list*l=&first->node;l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start>=v->address+v->size)break;
		int error=mm_pinned_remap_locked(v->mm,area,v->address+v->size,restore?area->prot:v->prot);
		if(error)return error;
	}
	return 0;
}

static int apply_maps(view_plan*plans,size_t count){
	for(size_t i=0;i<count;i++){
		view_plan*p=plans+i;
		const mm_pinned_view*v=p->view;
		for(;p->mapped<v->size;p->mapped+=PAGE_SIZE){
			int error=mmu_map_virt_to_phy(
				v->mm->root,v->address+p->mapped,mm_pinned_phys_at(v->memory,v->offset+p->mapped),
				PAGE_SIZE,prot_to_type(v->prot),prot_to_flags(v->prot)
			);
			if(error){
				for(size_t j=0;j<=i;j++){
					const mm_pinned_view*old=plans[j].view;
					for(size_t offset=0;offset<plans[j].mapped;offset+=PAGE_SIZE){
						(void)mmu_unmap_virt(old->mm->root,old->address+offset,PAGE_SIZE);
						arch_flush_tlb_page(old->address+offset);
					}
				}
				return error;
			}
			arch_flush_tlb_after_map(v->address+p->mapped);
		}
	}
	for(size_t i=0;i<count;i++){
		insert_area_locked(plans[i].view->mm,plans[i].prepared[0]);
		mm_mapped_pages_add_area(plans[i].view->mm,plans[i].prepared[0],
			plans[i].view->size/PAGE_SIZE);
		plans[i].prepared[0]=NULL;
	}
	return 0;
}

static int apply_protection(view_plan*plans,size_t count){
	for(size_t i=0;i<count;i++)if(plans[i].changed)split_protection(plans+i);
	for(size_t i=0;i<count;i++)if(plans[i].changed){
		int error=remap_protection(plans+i,false);
		if(error){
			for(size_t j=0;j<count;j++)if(plans[j].changed)(void)remap_protection(plans+j,true);
			return error;
		}
	}
	for(size_t i=0;i<count;i++)if(plans[i].changed){
		const mm_pinned_view*v=plans[i].view;
		vm_area*first=mm_find_area_locked(v->mm,v->address);
		for(list*l=&first->node;l;l=list_next(l)){
			container_val(area,l,vm_area,node);
			if(area->start>=v->address+v->size)break;
			mm_area_unaccount_locked(v->mm,area);
			area->prot=v->prot;
			mm_area_account_locked(v->mm,area);
		}
	}
	return 0;
}

int mm_pinned_views_apply(const mm_pinned_view*views,size_t count,mm_pinned_view_operation operation){
	int error=validate_arguments(views,count,operation);
	if(error||!count)return error;
	view_plan local_plans[2];
	view_mm local_mms[2];
	bool allocated=count>ARRAY_SIZE(local_plans);
	view_plan*plans=local_plans;
	view_mm*mms=local_mms;
	if(allocated){
		plans=mm_slab_alloc_flags(count*sizeof(*plans),0);
		mms=mm_slab_alloc_flags(count*sizeof(*mms),0);
	}
	if(!plans||!mms){
		mm_slab_free(plans);
		mm_slab_free(mms);
		return ENOMEM;
	}
	memzero(plans,count*sizeof(*plans));
	memzero(mms,count*sizeof(*mms));
	for(size_t i=0;i<count;i++)plans[i].view=views+i;
	size_t total=collect_mms(plans,count,mms);
	mm_inventory_update_begin();
	for(size_t i=0;i<total;i++)spinlock_lock(&mms[i].mm->lock);
	for(size_t i=0;i<count;i++){
		if(views[i].mm->released){
			error=ESRCH;
			goto done;
		}
		if(operation==MM_PINNED_VIEWS_MAP)error=prepare_map(plans+i);
		else error=prepare_existing(plans+i,operation);
		if(error)goto done;
		if(plans[i].changed)for(size_t j=0;j<total;j++)if(mms[j].mm==views[i].mm)mms[j].changed=true;
	}
	mm_invalidation_event event=MM_INVALIDATE_PROTECT;
	if(operation==MM_PINNED_VIEWS_MAP)event=MM_INVALIDATE_POPULATE;
	if(operation==MM_PINNED_VIEWS_UNMAP)event=MM_INVALIDATE_UNMAP;
	for(size_t i=0;i<total;i++)if(mms[i].changed){
		error=mm_notify_begin_locked(mms[i].mm,&mms[i].invalidation,mms[i].start,mms[i].end,event);
		if(error)goto done;
	}
	switch(operation){
		case MM_PINNED_VIEWS_MAP:error=apply_maps(plans,count);break;
		case MM_PINNED_VIEWS_PROTECT:
			error=apply_protection(plans,count);
			for(size_t i=0;i<total;i++)mm_pinned_merge_locked(mms[i].mm,&mms[i].released);
			break;
		case MM_PINNED_VIEWS_UNMAP:
			/* Complete populated coverage and every necessary boundary object
			 * were prepared above; removal now cannot require allocation. */
			for(size_t i=0;i<count;i++){
				const mm_pinned_view*v=views+i;
				error=unmap_areas_locked(
					v->mm,v->address,v->address+v->size,
					&plans[i].prepared[0],&plans[i].released
				);
				if(error)break;
			}
			break;
	}
done:
	for(size_t i=total;i;i--)mm_notify_end_locked(&mms[i-1].invalidation);
	for(size_t i=total;i;i--)spinlock_unlock(&mms[i-1].mm->lock);
	mm_inventory_update_end();
	for(size_t i=0;i<total;i++)release_deferred_areas(mms[i].released);
	for(size_t i=0;i<count;i++)release_deferred_areas(plans[i].released);
	for(size_t i=0;i<count;i++)for(unsigned j=0;j<ARRAY_SIZE(plans[i].prepared);j++){
		vm_area*area=plans[i].prepared[j];
		if(!area)continue;
		mm_pinned_unref(area->pinned);
		free(area);
	}
	if(allocated){
		mm_slab_free(mms);
		mm_slab_free(plans);
	}
	return error;
}
