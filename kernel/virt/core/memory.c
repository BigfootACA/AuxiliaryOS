/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/memory.h>
#include<kernel/core/spinlock.h>
#include<errno.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define VIRT_MEMORY_ACCESS_MASK (VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE)

struct virt_memory_view{
	unsigned refs;
	unsigned ipa_bits;
	unsigned slot_count;
	uint64_t generation;
	virt_memory_slot slots[];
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
	for(unsigned id=0;id<view->slot_count;id++){
		mm_pinned_unref(view->slots[id].backing);
		mm_user_pages_unref(view->slots[id].user_pages);
	}
	free(view);
}

virt_memory*virt_memory_create(unsigned ipa_bits){
	if(ipa_bits<VIRT_MEMORY_MIN_IPA_BITS||ipa_bits>VIRT_MEMORY_MAX_IPA_BITS)EPRET(EINVAL);
	virt_memory*memory=zalloc(sizeof(*memory));
	if(!memory)return NULL;
	memory->current=zalloc(sizeof(*memory->current)+VIRT_MEMORY_SLOT_COUNT*sizeof(virt_memory_slot));
	if(!memory->current){
		free(memory);
		return NULL;
	}
	memory->refs=1;
	spinlock_init(&memory->lock);
	memory->current->refs=1;
	memory->current->ipa_bits=ipa_bits;
	memory->current->slot_count=VIRT_MEMORY_SLOT_COUNT;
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

unsigned virt_memory_view_slot_count(const virt_memory_view*view){
	return view?view->slot_count:0;
}

int virt_memory_view_slot(const virt_memory_view*view,unsigned id,virt_memory_slot*slot){
	if(!view||!slot||id>=view->slot_count)return EINVAL;
	if(!view->slots[id].backing&&!view->slots[id].user_pages)return ENOENT;
	*slot=view->slots[id];
	return 0;
}

static int validate_slot(const virt_memory_view*view,unsigned id,const virt_memory_slot*slot){
	if((!!slot->backing==!!slot->user_pages)||!slot->size||(slot->address|slot->offset|slot->size)%PAGE_SIZE)return EINVAL;
	if(!slot->access||(slot->access&~VIRT_MEMORY_ACCESS_MASK))return EINVAL;
	uint64_t limit=UINT64_C(1)<<view->ipa_bits;
	if(slot->address>=limit||slot->size>limit-slot->address)return EINVAL;
	size_t backing_size=slot->backing?mm_pinned_size(slot->backing):mm_user_pages_size(slot->user_pages);
	if(slot->offset>backing_size||slot->size>backing_size-slot->offset)return EINVAL;
	if(slot->user_pages&&(slot->access&VIRT_MEMORY_WRITE)&&!mm_user_pages_allows_write(slot->user_pages))return EACCES;
	for(unsigned other=0;other<view->slot_count;other++){
		const virt_memory_slot*existing=&view->slots[other];
		if(other==id||(!existing->backing&&!existing->user_pages))continue;
		if(slot->address<existing->address+existing->size&&existing->address<slot->address+slot->size)return EEXIST;
	}
	return 0;
}

static virt_memory_view*copy_view(const virt_memory_view*old,unsigned id,const virt_memory_slot*slot,unsigned slots){
	if(!old||!slots)EPRET(EINVAL);
	if((size_t)slots>(SIZE_MAX-sizeof(*old))/sizeof(virt_memory_slot))EPRET(EOVERFLOW);
	if(old->generation==UINT64_MAX)EPRET(EOVERFLOW);
	virt_memory_view*next=zalloc(sizeof(*next)+(size_t)slots*sizeof(virt_memory_slot));
	if(!next)return NULL;
	next->refs=1;
	next->ipa_bits=old->ipa_bits;
	next->slot_count=slots;
	next->generation=old->generation+1;
	for(unsigned other=0;other<slots;other++){
		const virt_memory_slot*source=NULL;
		if(other==id)source=slot;
		else if(other<old->slot_count)source=&old->slots[other];
		if(!source)continue;
		next->slots[other]=*source;
		mm_pinned_ref(source->backing);
		mm_user_pages_ref(source->user_pages);
	}
	return next;
}

virt_memory_view*virt_memory_view_replace(const virt_memory_view*old,unsigned id,const virt_memory_slot*slot){
	if(!old||id>=old->slot_count)EPRET(EINVAL);
	int result;
	if(slot){
		if((result=validate_slot(old,id,slot)))EPRET(result);
	}else if(!old->slots[id].backing&&!old->slots[id].user_pages){
		EPRET(ENOENT);
	}
	return copy_view(old,id,slot,old->slot_count);
}

virt_memory_view*virt_memory_view_clone(const virt_memory_view*view){
	if(!view)EPRET(EINVAL);
	return copy_view(view,view->slot_count,NULL,view->slot_count);
}

virt_memory_view*virt_memory_view_resize(const virt_memory_view*view,unsigned slots){
	if(!view||!slots)EPRET(EINVAL);
	for(unsigned id=slots;id<view->slot_count;id++)
		if(view->slots[id].backing||view->slots[id].user_pages)EPRET(EBUSY);
	return copy_view(view,UINT_MAX,NULL,slots);
}

static int replace_slot(virt_memory*memory,unsigned id,const virt_memory_slot*slot){
	if(!memory)return EINVAL;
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
	for(unsigned id=0;id<view->slot_count;id++){
		const virt_memory_slot*slot=&view->slots[id];
		if((!slot->backing&&!slot->user_pages)||address<slot->address||address-slot->address>=slot->size)continue;
		uint64_t offset=address-slot->address;
		if(size>slot->size-offset)return EFAULT;
		if(access&~slot->access)return EACCES;
		if(slot->user_pages&&!mm_user_pages_valid(slot->user_pages))return EAGAIN;
		uintn_t first;
		if(virt_memory_slot_page(slot,round_down(offset,PAGE_SIZE),&first))return EFAULT;
		if((access&VIRT_MEMORY_WRITE)&&!(virt_memory_slot_access(slot,round_down(offset,PAGE_SIZE))&VIRT_MEMORY_WRITE))return EACCES;
		*physical=first+(offset%PAGE_SIZE);
		/* A range result promises physical contiguity, including scatter pins. */
		for(size_t part=PAGE_SIZE-(offset%PAGE_SIZE);part<size;part+=PAGE_SIZE){
			uintn_t next;
			if((access&VIRT_MEMORY_WRITE)&&!(virt_memory_slot_access(slot,offset+part)&VIRT_MEMORY_WRITE))return EACCES;
			if(virt_memory_slot_page(slot,offset+part,&next)||next!=*physical+part)return EXDEV;
		}
		return 0;
	}
	return EFAULT;
}

bool virt_memory_view_valid(const virt_memory_view*view){
	if(!view)return false;
	for(unsigned id=0;id<view->slot_count;id++){
		if(view->slots[id].user_pages&&!mm_user_pages_valid(view->slots[id].user_pages))return false;
	}
	return true;
}

int virt_memory_slot_page(const virt_memory_slot*slot,size_t offset,uintn_t*physical){
	if(!slot||!physical||offset>=slot->size||offset%PAGE_SIZE)return EINVAL;
	if(slot->backing)*physical=mm_pinned_phys(slot->backing)+slot->offset+offset;
	else if(slot->user_pages)*physical=mm_user_pages_phys(slot->user_pages,(slot->offset+offset)/PAGE_SIZE);
	else return ENOENT;
	return *physical==UINTN_MAX?EFAULT:0;
}

unsigned virt_memory_slot_access(const virt_memory_slot*slot,size_t offset){
	unsigned access=slot->access;
	if(slot->user_pages&&!mm_user_pages_page_writable(slot->user_pages,(slot->offset+offset)/PAGE_SIZE))access&=~VIRT_MEMORY_WRITE;
	return access;
}
