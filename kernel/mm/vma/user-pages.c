/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vma-private.h"
#include<kernel/mm/user-pages.h>

typedef struct user_pin_entry{
	uintn_t physical;
	page*frame;
	mm_pinned_region*region;
	bool writable;
}user_pin_entry;

struct mm_user_pages{
	unsigned refs;
	unsigned access;
	bool valid;
	bool building;
	size_t count;
	mm_notifier notifier;
	user_pin_entry entries[];
};

static int user_pin_invalidate(mm_notifier*subscription,const mm_invalidation*range){
	mm_user_pages*pages=subscription->private;
	/* Construction faults only touch the not-yet-pinned suffix. Observe any
	 * mutation of the completed prefix while allowing our own later CoW. */
	uintn_t completed=subscription->start+pages->count*PAGE_SIZE;
	if(pages->building&&range->event!=MM_INVALIDATE_RELEASE&&range->start>=completed)return 0;
	__atomic_store_n(&pages->valid,false,__ATOMIC_RELEASE);
	return 0;
}

static const mm_notifier_ops user_pin_ops={.start=user_pin_invalidate};

mm_user_pages*mm_user_pages_ref(mm_user_pages*pages){
	if(pages)__atomic_add_fetch(&pages->refs,1,__ATOMIC_RELAXED);
	return pages;
}

void mm_user_pages_unref(mm_user_pages*pages){
	if(!pages||__atomic_sub_fetch(&pages->refs,1,__ATOMIC_ACQ_REL))return;
	mm_notifier_unregister(&pages->notifier);
	for(size_t i=0;i<pages->count;i++){
		user_pin_entry*entry=&pages->entries[i];
		if(entry->region)mm_pinned_unref(entry->region);
		else if(entry->frame&&page_ref_dec(entry->frame)==0)free_page(entry->frame);
	}
	free(pages);
}

static mm_user_pages*pin_pages(mm_struct*mm,uintn_t address,size_t size,unsigned access,bool sparse){
	if(!mm||!size||(address|size)%PAGE_SIZE||!access||(access&~(MM_PIN_READ|MM_PIN_WRITE)))EPRET(EINVAL);
	if((!sparse&&address<VIRT_USER_START)||address>=VIRT_USER_END||size>VIRT_USER_END-address)EPRET(EFAULT);
	size_t count=size/PAGE_SIZE;
	if(count>(SIZE_MAX-sizeof(mm_user_pages))/sizeof(user_pin_entry))EPRET(EOVERFLOW);
	mm_user_pages*pages=zalloc(sizeof(*pages)+count*sizeof(user_pin_entry));
	if(!pages)return NULL;
	pages->refs=1;
	pages->access=access;
	pages->building=true;
	pages->notifier=(mm_notifier){
		.ops=&user_pin_ops,
		.private=pages,
		.start=address,
		.end=address+size,
	};
	int error=0;
	spinlock_lock(&mm->lock);
	error=mm_notifier_register_locked(mm,&pages->notifier);
	if(error)goto done;
	__atomic_store_n(&pages->valid,true,__ATOMIC_RELEASE);
	for(size_t index=0;index<count;index++){
		bool populated=false;
	retry:
		if(__atomic_load_n(&mm->released,__ATOMIC_ACQUIRE)||!mm_user_pages_valid(pages)){
			error=__atomic_load_n(&mm->released,__ATOMIC_ACQUIRE)?ESRCH:EAGAIN;
			break;
		}
		uintn_t va=address+index*PAGE_SIZE;
		user_pin_entry*entry=&pages->entries[index];
		entry->physical=UINTN_MAX;
		vm_area*area=find_area_locked(mm,va);
		if(!area||!(area->prot&(VM_READ|VM_WRITE))){
			if(sparse)goto captured;
			error=EFAULT;
			break;
		}
		/* Device mmap pointers alone do not promise RAM-page ownership.
		 * Explicit pinned VMAs provide that token independently of file type. */
		if(area->backing&&(area->flags&VM_SHARED)&&!(area->flags&VM_PINNED)&&area->backing->type!=FILE_NORMAL){
			if(sparse)goto captured;
			error=ENOTSUP;
			break;
		}
		bool write=(access&MM_PIN_WRITE)&&(area->prot&VM_WRITE);
		if((access&MM_PIN_WRITE)&&!write&&!sparse){
			error=EFAULT;
			break;
		}
		/*
		 * A private file page cannot be read under the mm lock.  Drop the
		 * lock once so the fault path can fill it, then revalidate the
		 * area and retry.
		 */
		if(!populated&&area->backing&&!(area->flags&VM_SHARED)){
			populated=true;
			spinlock_unlock(&mm->lock);
			error=mm_populate_user(mm,va);
			spinlock_lock(&mm->lock);
			if(error){
				if(sparse&&error==EFAULT){
					error=0;
					goto captured;
				}
				break;
			}
			if(!mm_user_pages_valid(pages)){
				error=EAGAIN;
				break;
			}
			goto retry;
		}
		if(area->backing){
			size_t length;
			if(area->offset<0||(uint64_t)area->offset>UINT64_MAX-(va-area->start)){
				error=EFAULT;
				break;
			}
			uint64_t offset=(uint64_t)area->offset+va-area->start;
			if(!file_get_size(area->backing,&length)&&offset>=length){
				if(sparse)goto captured;
				error=EFAULT;
				break;
			}
		}
		errno=0;
		void*data=user_page_kaddr_locked(mm,area,va,write);
		if(!data||(area->flags&VM_PFNMAP)){
			if(sparse&&(data||errno==EFAULT||!errno))goto captured;
			error=!data?(errno?:EFAULT):EFAULT;
			break;
		}
		entry->physical=mm_virt_to_phys((uintn_t)data);
		if(area->flags&VM_PINNED)entry->region=mm_pinned_ref(area->pinned);
		else{
			page*frame=phys_to_page(entry->physical);
			if(!frame||(frame->flags&(PAGE_FLAG_SLAB|PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL))||frame->order||page_ref_inc(frame)<=1){
				entry->physical=UINTN_MAX;
				if(sparse)goto captured;
				error=EFAULT;
				break;
			}
			entry->frame=frame;
		}
		entry->writable=write;
captured:
		pages->count++;
		if((index+1)%64==0&&index+1<count){
			spinlock_unlock(&mm->lock);
			task_yield();
			spinlock_lock(&mm->lock);
		}
	}
	pages->building=false;
done:
	spinlock_unlock(&mm->lock);
	if(error){
		mm_user_pages_unref(pages);
		EPRET(error);
	}
	return pages;
}

mm_user_pages*mm_user_pages_pin(mm_struct*mm,uintn_t address,size_t size,unsigned access){
	return pin_pages(mm,address,size,access,false);
}

mm_user_pages*mm_user_pages_pin_sparse(mm_struct*mm,uintn_t address,size_t size,unsigned access){
	return pin_pages(mm,address,size,access,true);
}

bool mm_user_pages_valid(const mm_user_pages*pages){
	return pages&&__atomic_load_n(&pages->valid,__ATOMIC_ACQUIRE);
}

bool mm_user_pages_allows_write(const mm_user_pages*pages){
	return pages&&(pages->access&MM_PIN_WRITE);
}

bool mm_user_pages_page_writable(const mm_user_pages*pages,size_t index){
	return pages&&index<pages->count&&pages->entries[index].writable;
}

size_t mm_user_pages_size(const mm_user_pages*pages){
	return pages?pages->count*PAGE_SIZE:0;
}

uintn_t mm_user_pages_phys(const mm_user_pages*pages,size_t index){
	return pages&&index<pages->count?pages->entries[index].physical:UINTN_MAX;
}
