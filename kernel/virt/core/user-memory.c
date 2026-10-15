/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/user-memory.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/notifier.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef virt_user_region user_memory_region;

struct virt_user_memory{
	unsigned refs;
	bool dead;
	mutex control;
	virt_vm*vm;
	mm_notifier notifier;
	user_memory_region regions[VIRT_MEMORY_SLOT_COUNT];
};

static int source_start(mm_notifier*subscription,const mm_invalidation*range){
	virt_user_memory*source=subscription->private;
	if(range->event==MM_INVALIDATE_RELEASE)__atomic_store_n(&source->dead,true,__ATOMIC_RELEASE);
	int result=virt_vm_invalidate_start(source->vm);
	if(result)virt_vm_invalidate_end(source->vm);
	return result;
}

static void source_end(mm_notifier*subscription,const mm_invalidation*range){
	(void)range;
	virt_user_memory*source=subscription->private;
	virt_vm_invalidate_end(source->vm);
}

static const mm_notifier_ops source_ops={.start=source_start,.end=source_end};

virt_user_memory*virt_user_memory_create(mm_struct*mm,virt_vm*vm){
	if(!mm||!vm)EPRET(EINVAL);
	virt_engine_info info;
	int result=virt_vm_get_info(vm,&info);
	if(result)EPRET(result);
	if(!(info.features&VIRT_ENGINE_INVALIDATE_MEMORY))EPRET(ENOTSUP);
	virt_user_memory*source=zalloc(sizeof(*source));
	if(!source)return NULL;
	source->refs=1;
	source->vm=virt_vm_ref(vm);
	mutex_init(&source->control,"virt-user-memory");
	source->notifier=(mm_notifier){
		.ops=&source_ops,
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

virt_user_memory*virt_user_memory_ref(virt_user_memory*source){
	if(source)__atomic_add_fetch(&source->refs,1,__ATOMIC_RELAXED);
	return source;
}

bool virt_user_memory_matches_mm(virt_user_memory*source,const mm_struct*mm){
	return source&&source->notifier.mm==mm&&!__atomic_load_n(&source->dead,__ATOMIC_ACQUIRE);
}

void virt_user_memory_unref(virt_user_memory*source){
	if(!source||__atomic_sub_fetch(&source->refs,1,__ATOMIC_ACQ_REL))return;
	int result;
	do{
		result=virt_vm_stop(source->vm);
		if(result)task_yield();
	}while(result==EINTR);
	mm_notifier_unregister(&source->notifier);
	virt_vm_unref(source->vm);
	free(source);
}

static int build_and_install(virt_user_memory*source,const user_memory_region*regions){
	if(__atomic_load_n(&source->dead,__ATOMIC_ACQUIRE))return ESRCH;
	virt_memory_view*old=virt_vm_memory(source->vm),*next=virt_memory_view_ref(old);
	int result=0;
	bool changed=false;
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
		const user_memory_region*region=&regions[id];
		mm_user_pages*pages=NULL;
		virt_memory_slot slot={0};
		if(region->size){
			unsigned access=MM_PIN_READ;
			if(region->access&VIRT_MEMORY_WRITE)access|=MM_PIN_WRITE;
			pages=mm_user_pages_pin_sparse(source->notifier.mm,region->user,region->size,access);
			if(!pages){
				result=errno?:ENOMEM;
				goto done;
			}
			slot=(virt_memory_slot){.address=region->guest,.size=region->size,.access=region->access,.user_pages=pages};
		}else{
			virt_memory_slot existing;
			if(virt_memory_view_slot(next,id,&existing)||!existing.user_pages)continue;
		}
		virt_memory_view*candidate=virt_memory_view_replace(next,id,region->size?&slot:NULL);
		mm_user_pages_unref(pages);
		if(!candidate){
			result=errno?:ENOMEM;
			goto done;
		}
		virt_memory_view_unref(next);
		next=candidate;
		changed=true;
	}
	if(!changed){
		virt_memory_view_unref(next);
		next=virt_memory_view_clone(old);
		if(!next){
			result=errno?:ENOMEM;
			goto done;
		}
	}
	result=virt_vm_replace_memory(source->vm,old,next);
done:
	virt_memory_view_unref(next);
	virt_memory_view_unref(old);
	return result;
}

int virt_user_memory_set_slot(virt_user_memory*source,unsigned id,uint64_t guest,uintn_t user,size_t size,unsigned access){
	if(!source||id>=VIRT_MEMORY_SLOT_COUNT)return EINVAL;
	if(size&&((guest|user|size)%PAGE_SIZE||!access||(access&~(VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE))))return EINVAL;
	int result=mutex_lock(&source->control);
	if(result)return result;
	user_memory_region*next=malloc(sizeof(source->regions));
	if(!next){
		mutex_unlock(&source->control);
		return ENOMEM;
	}
	memcpy(next,source->regions,sizeof(source->regions));
	next[id]=(user_memory_region){.guest=guest,.user=user,.size=size,.access=access};
	result=build_and_install(source,next);
	if(!result)memcpy(source->regions,next,sizeof(source->regions));
	free(next);
	mutex_unlock(&source->control);
	return result;
}

int virt_user_memory_refresh(virt_user_memory*source){
	if(!source)return EINVAL;
	int result=mutex_lock(&source->control);
	if(result)return result;
	result=build_and_install(source,source->regions);
	mutex_unlock(&source->control);
	return result;
}

int virt_user_memory_define_slot(virt_user_memory*source,unsigned id,const virt_user_region*region){
	if(!source||!region||id>=VIRT_MEMORY_SLOT_COUNT)return EINVAL;
	if(region->size){
		if((region->guest|region->user|region->size)%PAGE_SIZE||!region->access)return EINVAL;
		if(region->access&~(VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE))return EINVAL;
		if(region->user>=VIRT_USER_END||region->size>VIRT_USER_END-region->user)return EFAULT;
	}
	int result=mutex_lock(&source->control);
	if(result)return result;
	if(__atomic_load_n(&source->dead,__ATOMIC_ACQUIRE)){
		result=ESRCH;
		goto done;
	}
	virt_memory_view*view=virt_vm_memory(source->vm);
	uint64_t limit=UINT64_C(1)<<virt_memory_view_ipa_bits(view);
	virt_memory_view_unref(view);
	if(region->size){
		if(region->guest>=limit||region->size>limit-region->guest){
			result=EINVAL;
			goto done;
		}
		for(unsigned other=0;other<VIRT_MEMORY_SLOT_COUNT;other++){
			const virt_user_region*existing=&source->regions[other];
			if(other==id||!existing->size)continue;
			if(region->guest<existing->guest+existing->size&&existing->guest<region->guest+region->size){
				result=EEXIST;
				goto done;
			}
		}
	}
	result=virt_vm_invalidate_start(source->vm);
	if(!result)source->regions[id]=*region;
	virt_vm_invalidate_end(source->vm);
done:
	mutex_unlock(&source->control);
	return result;
}

int virt_user_memory_lookup(virt_user_memory*source,uint64_t address,virt_user_region*region){
	if(!source||!region)return EINVAL;
	int result=mutex_lock(&source->control);
	if(result)return result;
	result=ENOENT;
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
		const virt_user_region*current=&source->regions[id];
		if(!current->size||address<current->guest||address-current->guest>=current->size)continue;
		*region=*current;
		result=0;
		break;
	}
	mutex_unlock(&source->control);
	return result;
}

int virt_user_memory_get_slot(virt_user_memory*source,unsigned id,virt_user_region*region){
	if(!source||!region||id>=VIRT_MEMORY_SLOT_COUNT)return EINVAL;
	int result=mutex_lock(&source->control);
	if(result)return result;
	*region=source->regions[id];
	mutex_unlock(&source->control);
	return 0;
}
