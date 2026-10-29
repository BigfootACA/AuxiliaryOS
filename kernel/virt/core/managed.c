/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vm-objects.h"
#include<errno.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<string.h>

static int native_alloc(virt_vm*vm,size_t size){
	if(vm->owned_size||vm->vcpus)return EBUSY;
	if(size>vm->info.max_memory_size||(size&(PAGE_SIZE-1)))return EINVAL;
	for(unsigned i=0;i<virt_memory_view_slot_count(vm->memory);i++){
		virt_memory_slot slot;
		if(!virt_memory_view_slot(vm->memory,i,&slot))return EBUSY;
	}
	virt_memory_view*view=virt_memory_view_ref(vm->memory);
	int result=0;
	for(unsigned id=0;size;id++){
		size_t bytes=MIN(size,(size_t)(PAGE_SIZE<<9));
		unsigned order=0;
		while((PAGE_SIZE<<order)<bytes)order++;
		mm_pinned_region*pin=mm_pinned_alloc(order);
		if(!pin){result=errno?:ENOMEM;break;}
		virt_memory_slot slot={.address=UINT64_C(0x40000000)+(size_t)id*(PAGE_SIZE<<9),.size=bytes,
			.backing=pin,.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE};
		virt_memory_view*next=virt_memory_view_replace(view,id,&slot);
		mm_pinned_unref(pin);
		if(!next){result=errno?:ENOMEM;break;}
		virt_memory_view_unref(view);
		view=next;
		size-=bytes;
	}
	if(!result)result=virt_vm_install_memory_locked(vm,view);
	virt_memory_view_unref(view);
	return result;
}

static int native_copy(virt_vm*vm,size_t offset,void*data,size_t size,bool write){
	if(offset>vm->owned_size||size>vm->owned_size-offset)return EINVAL;
	while(size){
		unsigned id=offset/(PAGE_SIZE<<9);
		size_t at=offset%(PAGE_SIZE<<9);
		virt_memory_slot slot;
		int result=virt_memory_view_slot(vm->memory,id,&slot);
		if(result)return result;
		size_t bytes=MIN(size,slot.size-at);
		uint8_t*p=(uint8_t*)mm_pinned_data(slot.backing)+at;
		if(write){memcpy(p,data,bytes);cache_wb_data(p,bytes);cache_inv_ins(p,bytes);}
		else memcpy(data,p,bytes);
		data=(uint8_t*)data+bytes;
		offset+=bytes;
		size-=bytes;
	}
	return 0;
}

static int native_reclaim(virt_vm*vm){
	if(!vm->stopped||vm->active)return EBUSY;
	if(!vm->owned_size)return 0;
	virt_memory_view*view=virt_memory_view_ref(vm->memory);
	for(unsigned i=0;i<virt_memory_view_slot_count(view);i++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(view,i,&slot))continue;
		virt_memory_view*next=virt_memory_view_replace(view,i,NULL);
		if(!next){virt_memory_view_unref(view);return errno?:ENOMEM;}
		virt_memory_view_unref(view);
		view=next;
	}
	int result=vm->engine->ops->replace_memory(vm->backend,view);
	if(!result){
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		virt_memory_view*old=vm->memory;
		vm->memory=view;
		vm->owned_size=0;
		spinlock_unlock_irqrestore(&vm->lock,flags);
		virt_memory_view_unref(old);
	}else virt_memory_view_unref(view);
	return result;
}

int virt_vm_capability(const virt_vm*vm,virt_capability capability){
	if(!vm||!capability)return EINVAL;
	return (vm->info.capabilities&capability)==capability?0:ENOTSUP;
}

int virt_vm_alloc_memory(virt_vm*vm,size_t size){
	if(!vm||!size)return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_DEDICATED_MEMORY))return ENOTSUP;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->stopped?ESHUTDOWN:
		vm->engine->ops->alloc_memory?vm->engine->ops->alloc_memory(vm->backend,size):native_alloc(vm,size);
	if(!result)vm->owned_size=size;
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_copy_memory(virt_vm*vm,size_t offset,void*data,size_t size,bool write){
	if(!vm||(size&&!data))return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_DEDICATED_MEMORY))return ENOTSUP;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->destroyed?ESHUTDOWN:offset>vm->owned_size||size>vm->owned_size-offset?EINVAL:
		vm->engine->ops->copy_memory?vm->engine->ops->copy_memory(vm->backend,offset,data,size,write):native_copy(vm,offset,data,size,write);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_memory_range(virt_vm*vm,size_t offset,size_t size){
	if(!vm)return EINVAL;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->destroyed?ESHUTDOWN:offset>vm->owned_size||
		size>vm->owned_size-offset?EINVAL:0;
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_boot(virt_vm*vm,const virt_boot*boot){
	if(!vm||!boot)return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_IMAGE_BOOT))return ENOTSUP;
	if(virt_vm_capability(vm,boot->lend?VIRT_CAP_MEMORY_LEND:VIRT_CAP_MEMORY_SHARE))return ENOTSUP;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->stopped?ESHUTDOWN:!boot->dtb_size||boot->dtb_offset>vm->owned_size||
		boot->dtb_size>vm->owned_size-boot->dtb_offset?EINVAL:vm->engine->ops->boot(vm->backend,boot);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_reset(virt_vm*vm){
	if(!vm)return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_IMAGE_BOOT))return ENOTSUP;
	int result=virt_vm_stop(vm);
	if(result)return result;
	result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->destroyed?ESHUTDOWN:vm->engine->ops->reset_vm(vm->backend);
	if(!result){
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		vm->stopped=false;
		for(virt_vcpu*cpu=vm->vcpus;cpu;cpu=cpu->next)__atomic_store_n(&cpu->stopped,false,__ATOMIC_RELEASE);
		spinlock_unlock_irqrestore(&vm->lock,flags);
	}
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_reclaim_memory(virt_vm*vm){
	if(!vm)return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_DEDICATED_MEMORY))return ENOTSUP;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->engine->ops->reclaim_memory?vm->engine->ops->reclaim_memory(vm->backend):native_reclaim(vm);
	if(!result)vm->owned_size=0;
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_doorbell(virt_vm*vm,unsigned label,uint64_t flags){
	if(!vm||!flags)return EINVAL;
	if(virt_vm_capability(vm,VIRT_CAP_DOORBELL))return ENOTSUP;
	int result=mutex_lock(&vm->control);
	if(result)return result;
	result=vm->stopped?ESHUTDOWN:vm->engine->ops->doorbell(vm->backend,label,flags);
	mutex_unlock(&vm->control);
	return result;
}

int virt_vm_irq_level(virt_vm*vm,unsigned intid,bool asserted){
	if(!vm||!intid)return EINVAL;
	if(!vm->engine->ops->set_irq_level)return ENOTSUP;
	/* Level changes come from model workers, so no control mutex: a
	 * dispatch may already hold it while its model raises a line. */
	return vm->engine->ops->set_irq_level(vm->backend,intid,asserted);
}

int virt_vm_shutdown(virt_vm*vm){
	if(!vm)return EINVAL;
	int result=virt_vm_stop(vm);
	if(result)return result;
	result=mutex_lock(&vm->control);
	if(result)return result;
	if(vm->destroyed)result=0;
	else if(vm->engine->ops->shutdown_vm)result=vm->engine->ops->shutdown_vm(vm->backend);
	else if(vm->owned_size)result=vm->engine->ops->reclaim_memory?vm->engine->ops->reclaim_memory(vm->backend):native_reclaim(vm);
	if(!result){vm->destroyed=true;vm->owned_size=0;}
	mutex_unlock(&vm->control);
	return result;
}
