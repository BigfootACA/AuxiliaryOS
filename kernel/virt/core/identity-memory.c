/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/virt/identity-memory.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/notifier.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

typedef struct identity_range{
	uintn_t start;
	size_t size;
	unsigned access;
}identity_range;

struct virt_identity_memory{
	virt_vm*vm;
	mm_notifier notifier;
	mutex control;
	virt_memory_view*snapshot;
	uint64_t snapshot_epoch;
	uint64_t epoch;
	bool dead;
};

static int invalidate_start(mm_notifier*notifier,const mm_invalidation*range){
	virt_identity_memory*source=notifier->private;
	__atomic_add_fetch(&source->epoch,1,__ATOMIC_RELEASE);
	if(range->event==MM_INVALIDATE_RELEASE)__atomic_store_n(&source->dead,true,__ATOMIC_RELEASE);
	int result=virt_vm_invalidate_start(source->vm);
	if(result)virt_vm_invalidate_end(source->vm);
	return result;
}

static void invalidate_end(mm_notifier*notifier,const mm_invalidation*range){
	(void)range;
	virt_identity_memory*source=notifier->private;
	virt_vm_invalidate_end(source->vm);
}

static const mm_notifier_ops identity_ops={.start=invalidate_start,.end=invalidate_end};

virt_identity_memory*virt_identity_memory_create(mm_struct*mm,virt_vm*vm){
	if(!mm||!vm)EPRET(EINVAL);
	virt_engine_info info;
	int result=virt_vm_get_info(vm,&info);
	if(result)EPRET(result);
	if(!(info.features&VIRT_ENGINE_INVALIDATE_MEMORY))EPRET(ENOTSUP);
	virt_identity_memory*source=zalloc(sizeof(*source));
	if(!source)return NULL;
	source->vm=virt_vm_ref(vm);
	mutex_init(&source->control,"virt-identity-memory");
	source->notifier=(mm_notifier){
		.ops=&identity_ops,
		.private=source,
		.start=VIRT_USER_START,
		.end=VIRT_USER_END,
	};
	if((result=mm_notifier_register(mm,&source->notifier))){
		virt_vm_unref(source->vm);
		free(source);
		EPRET(result);
	}
	return source;
}

void virt_identity_memory_destroy(virt_identity_memory*source){
	if(!source)return;
	int result;
	do{
		result=virt_vm_stop(source->vm);
		if(result)task_yield();
	}while(result==EINTR);
	mm_notifier_unregister(&source->notifier);
	virt_memory_view_unref(source->snapshot);
	virt_vm_unref(source->vm);
	free(source);
}

static int capture(virt_identity_memory*source,identity_range*ranges,unsigned capacity,unsigned*count,uint64_t*epoch){
	mm_struct*mm=source->notifier.mm;
	int result=0;
	*count=0;
	spinlock_lock(&mm->lock);
	*epoch=__atomic_load_n(&source->epoch,__ATOMIC_ACQUIRE);
	if(mm->released||__atomic_load_n(&source->dead,__ATOMIC_ACQUIRE))result=ESRCH;
	else for(list*node=list_first(mm->areas);node;node=list_next(node)){
		container_val(area,node,vm_area,node);
		if(!(area->flags&VM_PINNED)||!area->pinned||!area->prot||area->offset<0)continue;
		if(area->start!=mm_pinned_phys(area->pinned)+(uintn_t)area->offset)continue;
		if(*count==UINT_MAX){
			result=EOVERFLOW;
			break;
		}
		unsigned access=0;
		if(area->prot&VM_READ)access|=VIRT_MEMORY_READ;
		if(area->prot&VM_WRITE)access|=VIRT_MEMORY_WRITE;
		if(area->prot&VM_EXEC)access|=VIRT_MEMORY_EXECUTE;
		if(!access)continue;
		if(*count<capacity)ranges[*count]=(identity_range){.start=area->start,.size=area->end-area->start,.access=access};
		(*count)++;
	}
	spinlock_unlock(&mm->lock);
	if(!result&&*count>capacity)result=ENOSPC;
	return result;
}

static int replace(virt_memory_view**view,unsigned id,const virt_memory_slot*slot){
	virt_memory_view*next=virt_memory_view_replace(*view,id,slot);
	if(!next)return errno?:ENOMEM;
	virt_memory_view_unref(*view);
	*view=next;
	return 0;
}

static mm_user_pages*reuse_pages(virt_identity_memory*source,virt_memory_view*old,const identity_range*range){
	/* Only our last committed view proves pin origin. An external publisher
	 * with matching addresses must not substitute frames from a different MM. */
	if(old!=source->snapshot)return NULL;
	for(unsigned id=0;id<virt_memory_view_slot_count(old);id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(old,id,&slot))continue;
		if(slot.address!=range->start||slot.size!=range->size||slot.access!=range->access||slot.offset)continue;
		if(slot.user_pages&&mm_user_pages_valid(slot.user_pages))return mm_user_pages_ref(slot.user_pages);
	}
	return NULL;
}

static int validate_publication(virt_identity_memory*source,uint64_t epoch){
	if(__atomic_load_n(&source->epoch,__ATOMIC_ACQUIRE)==epoch)return 0;
	/* An added VMA need not invalidate any old pin. If it raced publication,
	 * keep entry closed until a snapshot including that mapping is installed. */
	int result=virt_vm_invalidate_start(source->vm);
	virt_vm_invalidate_end(source->vm);
	return result?:EAGAIN;
}

int virt_identity_memory_refresh(virt_identity_memory*source){
	if(!source)return EINVAL;
	int result=mutex_lock(&source->control);
	if(result)return result;
	identity_range*ranges=NULL;
	virt_memory_view*old=virt_vm_memory(source->vm),*next=NULL;
	unsigned count=0;
	unsigned capacity=virt_memory_view_slot_count(old);
	uint64_t epoch=__atomic_load_n(&source->epoch,__ATOMIC_ACQUIRE);
	if(old==source->snapshot&&epoch==source->snapshot_epoch&&virt_memory_view_valid(old)){
		result=virt_vm_rearm_memory(source->vm,old);
		if(!result)result=validate_publication(source,epoch);
		goto done;
	}
	for(;;){
		if(!capacity||(size_t)capacity>SIZE_MAX/sizeof(*ranges)){
			result=EOVERFLOW;
			goto done;
		}
		ranges=malloc((size_t)capacity*sizeof(*ranges));
		if(!ranges){
			result=ENOMEM;
			goto done;
		}
		result=capture(source,ranges,capacity,&count,&epoch);
		if(result!=ENOSPC)break;
		free(ranges);
		ranges=NULL;
		capacity=count;
		task_yield();
	}
	if(result)goto done;
	next=virt_memory_view_resize(old,capacity);
	if(!next){
		result=errno?:ENOMEM;
		goto done;
	}
	for(unsigned id=0;id<virt_memory_view_slot_count(next);id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(next,id,&slot))continue;
		if((result=replace(&next,id,NULL)))goto done;
	}
	for(unsigned id=0;id<count;id++){
		identity_range*range=&ranges[id];
		unsigned access=MM_PIN_READ;
		if(range->access&VIRT_MEMORY_WRITE)access|=MM_PIN_WRITE;
		mm_user_pages*pages=reuse_pages(source,old,range);
		if(!pages)pages=mm_user_pages_pin(source->notifier.mm,range->start,range->size,access);
		if(!pages){
			result=errno?:ENOMEM;
			if (__atomic_load_n(&source->epoch, __ATOMIC_ACQUIRE) != epoch)
				result = EAGAIN;
			goto done;
		}
		virt_memory_slot slot={.address=range->start,.size=range->size,.access=range->access,.user_pages=pages};
		result=replace(&next,id,&slot);
		mm_user_pages_unref(pages);
		if(result)goto done;
	}
	if(__atomic_load_n(&source->epoch,__ATOMIC_ACQUIRE)!=epoch){
		result=EAGAIN;
		goto done;
	}
	result=virt_vm_replace_memory(source->vm,old,next);
	if(!result)result=validate_publication(source,epoch);
	if(!result){
		virt_memory_view*previous=source->snapshot;
		source->snapshot=virt_memory_view_ref(next);
		source->snapshot_epoch=epoch;
		virt_memory_view_unref(previous);
	}
done:
	virt_memory_view_unref(next);
	virt_memory_view_unref(old);
	free(ranges);
	mutex_unlock(&source->control);
	return result;
}
