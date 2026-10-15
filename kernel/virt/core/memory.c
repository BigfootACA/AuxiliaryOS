/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/memory.h>
#include<kernel/core/spinlock.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>

#define VIRT_MEMORY_ACCESS_MASK (VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE)

struct virt_memory_view{
	unsigned refs;
	unsigned ipa_bits;
	uint64_t generation;
	virt_memory_slot slots[VIRT_MEMORY_SLOT_COUNT];
};

struct virt_memory{
	unsigned refs;
	spinlock lock;
	virt_memory_view*current;
};

virt_memory_view*virt_memory_view_ref(virt_memory_view*view){
	if(view)__atomic_add_fetch(&view->refs,1,__ATOMIC_RELAXED);
	return view;
}

void virt_memory_view_unref(virt_memory_view*view){
	if(!view||__atomic_sub_fetch(&view->refs,1,__ATOMIC_ACQ_REL))return;
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++)mm_pinned_unref(view->slots[id].backing);
	free(view);
}

virt_memory*virt_memory_create(unsigned ipa_bits){
	if(ipa_bits<VIRT_MEMORY_MIN_IPA_BITS||ipa_bits>VIRT_MEMORY_MAX_IPA_BITS)EPRET(EINVAL);
	virt_memory*memory=zalloc(sizeof(*memory));
	if(!memory)return NULL;
	memory->current=zalloc(sizeof(*memory->current));
	if(!memory->current){
		free(memory);
		return NULL;
	}
	memory->refs=1;
	spinlock_init(&memory->lock);
	memory->current->refs=1;
	memory->current->ipa_bits=ipa_bits;
	memory->current->generation=1;
	return memory;
}

virt_memory*virt_memory_ref(virt_memory*memory){
	if(memory)__atomic_add_fetch(&memory->refs,1,__ATOMIC_RELAXED);
	return memory;
}

void virt_memory_unref(virt_memory*memory){
	if(!memory||__atomic_sub_fetch(&memory->refs,1,__ATOMIC_ACQ_REL))return;
	virt_memory_view_unref(memory->current);
	free(memory);
}

virt_memory_view*virt_memory_acquire(virt_memory*memory){
	if(!memory)return NULL;
	uintn_t flags=spinlock_lock_irqsave(&memory->lock);
	virt_memory_view*view=virt_memory_view_ref(memory->current);
	spinlock_unlock_irqrestore(&memory->lock,flags);
	return view;
}

uint64_t virt_memory_view_generation(const virt_memory_view*view){
	return view?view->generation:0;
}

unsigned virt_memory_view_ipa_bits(const virt_memory_view*view){
	return view?view->ipa_bits:0;
}

int virt_memory_view_slot(const virt_memory_view*view,unsigned id,virt_memory_slot*slot){
	if(!view||!slot||id>=VIRT_MEMORY_SLOT_COUNT)return EINVAL;
	if(!view->slots[id].backing)return ENOENT;
	*slot=view->slots[id];
	return 0;
}

static int validate_slot(const virt_memory_view*view,unsigned id,const virt_memory_slot*slot){
	if(!slot->backing||!slot->size||(slot->address|slot->offset|slot->size)%PAGE_SIZE)return EINVAL;
	if(!slot->access||(slot->access&~VIRT_MEMORY_ACCESS_MASK))return EINVAL;
	uint64_t limit=UINT64_C(1)<<view->ipa_bits;
	if(slot->address>=limit||slot->size>limit-slot->address)return EINVAL;
	size_t backing_size=mm_pinned_size(slot->backing);
	if(slot->offset>backing_size||slot->size>backing_size-slot->offset)return EINVAL;
	for(unsigned other=0;other<VIRT_MEMORY_SLOT_COUNT;other++){
		const virt_memory_slot*existing=&view->slots[other];
		if(other==id||!existing->backing)continue;
		if(slot->address<existing->address+existing->size&&existing->address<slot->address+slot->size)return EEXIST;
	}
	return 0;
}

virt_memory_view*virt_memory_view_replace(const virt_memory_view*old,unsigned id,const virt_memory_slot*slot){
	if(!old||id>=VIRT_MEMORY_SLOT_COUNT)EPRET(EINVAL);
	int result;
	if(slot){
		if((result=validate_slot(old,id,slot)))EPRET(result);
	}else if(!old->slots[id].backing){
		EPRET(ENOENT);
	}
	if(old->generation==UINT64_MAX)EPRET(EOVERFLOW);
	virt_memory_view*next=zalloc(sizeof(*next));
	if(!next)return NULL;
	next->refs=1;
	next->ipa_bits=old->ipa_bits;
	next->generation=old->generation+1;
	for(unsigned other=0;other<VIRT_MEMORY_SLOT_COUNT;other++){
		const virt_memory_slot*source=other==id?slot:&old->slots[other];
		if(!source)continue;
		next->slots[other]=*source;
		mm_pinned_ref(source->backing);
	}
	return next;
}

static int replace_slot(virt_memory*memory,unsigned id,const virt_memory_slot*slot){
	if(!memory||id>=VIRT_MEMORY_SLOT_COUNT)return EINVAL;
	virt_memory_view*old=virt_memory_acquire(memory),*next=virt_memory_view_replace(old,id,slot);
	int result=0;
	if(!next){
		result=errno?:ENOMEM;
		goto done;
	}
	uintn_t flags=spinlock_lock_irqsave(&memory->lock);
	if(memory->current!=old)result=EAGAIN;
	else memory->current=next;
	spinlock_unlock_irqrestore(&memory->lock,flags);
	if(!result){
		next=NULL;
		/* Drop the former memory-object ownership outside the lock. */
		virt_memory_view_unref(old);
	}
done:
	virt_memory_view_unref(next);
	virt_memory_view_unref(old);
	return result;
}

int virt_memory_set_slot(virt_memory*memory,unsigned id,const virt_memory_slot*slot){
	if(!slot)return EINVAL;
	return replace_slot(memory,id,slot);
}

int virt_memory_remove_slot(virt_memory*memory,unsigned id){
	return replace_slot(memory,id,NULL);
}

int virt_memory_translate(const virt_memory_view*view,uint64_t address,size_t size,unsigned access,uintn_t*physical){
	if(!view||!physical||!size||!access||(access&~VIRT_MEMORY_ACCESS_MASK))return EINVAL;
	uint64_t limit=UINT64_C(1)<<view->ipa_bits;
	if(address>=limit||size>limit-address)return EFAULT;
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
		const virt_memory_slot*slot=&view->slots[id];
		if(!slot->backing||address<slot->address||address-slot->address>=slot->size)continue;
		uint64_t offset=address-slot->address;
		if(size>slot->size-offset)return EFAULT;
		if(access&~slot->access)return EACCES;
		*physical=mm_pinned_phys(slot->backing)+slot->offset+offset;
		return 0;
	}
	return EFAULT;
}
