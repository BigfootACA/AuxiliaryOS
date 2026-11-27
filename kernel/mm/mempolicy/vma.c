/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../vma/vma-private.h"
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/numa.h>

int mempolicy_vma_get(mm_struct*mm,uintn_t address,mempolicy_t**out){
	vm_area*a;
	if(!mm||!out)RET(EINVAL);
	*out=NULL;
	spinlock_lock(&mm->lock);
	a=find_area_locked(mm,address);
	if(a){
		*out=mempolicy_ref(a->mempolicy);
		if(has_bit(a->flags,VM_SHARED)&&a->backing&&shmem_file_is(a->backing)){
			mempolicy_t*shared=shmem_file_get_mempolicy(a->backing);
			if(shared){
				mempolicy_put(*out);
				*out=shared;
			}
		}
	}
	spinlock_unlock(&mm->lock);
	return a?0:EFAULT;
}

static bool range_covered_locked(mm_struct*mm,uintn_t start,uintn_t end){
	uintn_t cursor=start;
	while(cursor<end){
		vm_area*a=find_area_locked(mm,cursor);
		if(!a||a->start>cursor)return false;
		cursor=MIN(a->end,end);
	}
	return true;
}

int mempolicy_bind_vma(mm_struct*mm,uintn_t start,size_t len,mempolicy_t*policy){
	list*l,*next;
	uintn_t end;
	int error=0;
	if(!mm)RET(EINVAL);
	if(!len)return 0;
	if(start>UINTN_MAX-(PAGE_SIZE-1)||len>UINTN_MAX-start-(PAGE_SIZE-1))
		RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	spinlock_lock(&mm->lock);
	if(policy&&!range_covered_locked(mm,start,end)){
		spinlock_unlock(&mm->lock);
		RET(ENOMEM);
	}
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		next=list_next(l);
		if(a->end<=start||a->start>=end)continue;
		if(a->start<start){
			error=split_area_locked(mm,a,start);
			if(error)break;
			next=list_next(&a->node);
			continue;
		}
		if(a->end>end){
			error=split_area_locked(mm,a,end);
			if(error)break;
			next=list_next(&a->node);
		}
		mempolicy_t*old=a->mempolicy;
		a->mempolicy=mempolicy_ref(policy);
		mempolicy_put(old);
		if(has_bit(a->flags,VM_SHARED)&&a->backing&&shmem_file_is(a->backing))
			shmem_file_set_mempolicy(a->backing,policy);
	}while((l=next));
	spinlock_unlock(&mm->lock);
	return error;
}

int mempolicy_check_vma(
	mm_struct*mm,uintn_t start,size_t len,const nodemask_t*allowed
){
	uintn_t end;
	int result=0;
	if(!mm||!allowed)RET(EINVAL);
	if(!len)return 0;
	if(start>UINTN_MAX-(PAGE_SIZE-1)||len>UINTN_MAX-start-(PAGE_SIZE-1))
		RET(EINVAL);
	start=round_down(start,PAGE_SIZE);
	end=round_up(start+len,PAGE_SIZE);
	spinlock_lock(&mm->lock);
	for(uintn_t va=start;va<end;va+=PAGE_SIZE){
		uint8_t level=0;
		table_desc*d=mmu_lookup_map_in(mm->root,va,&level);
		if(!table_desc_present(d)||level!=MMU_LAST_LEVEL)continue;
		page*p=phys_to_page(ADDR_FROM_PAGE(d->page));
		if(!p)continue;
		if(!nodemask_test(allowed,p->nid)){
			result=EIO;
			break;
		}
	}
	spinlock_unlock(&mm->lock);
	return result;
}

int mempolicy_rebind_task(task*t,const nodemask_t*allowed){
	mempolicy_t*policy;
	if(!t||!allowed)RET(EINVAL);
	spinlock_lock(&t->mempolicy_lock);
	policy=t->mempolicy;
	if(policy)mempolicy_rebind(policy,allowed);
	spinlock_unlock(&t->mempolicy_lock);
	return 0;
}

int mempolicy_rebind_mm(mm_struct*mm,const nodemask_t*allowed){
	list*l;
	if(!mm||!allowed)RET(EINVAL);
	spinlock_lock(&mm->lock);
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(a->mempolicy)mempolicy_rebind(a->mempolicy,allowed);
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	return 0;
}

int mempolicy_migrate_mm(mm_struct*mm,const nodemask_t*allowed){
	uintn_t cursor=0,address;
	int nid,target,failures=0;
	if(!mm||!allowed)RET(EINVAL);
	while(!mm_next_mapped_page(mm,cursor,&address,&nid)){
		cursor=address+PAGE_SIZE;
		if(nodemask_test(allowed,(unsigned)nid))continue;
		target=numa_nearest_memory_node(nid,allowed);
		if(target==NUMA_NO_NODE||target==nid)continue;
		if(mm_migrate_user_page_to(mm,address,target,true))failures++;
	}
	return failures;
}
