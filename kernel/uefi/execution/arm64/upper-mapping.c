/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/mm/page.h>
#include<limits.h>

typedef struct efi_upper_page{
	list node;
	list index_node;
	uint64_t virtual;
	mm_pinned_region*pin;
	size_t offset;
	uint32_t permissions;
	bool active;
}efi_upper_page;

static uint64_t page_hash(uint64_t virtual){
	uint64_t page=virtual/PAGE_SIZE;
	return hash_bytes(&page,sizeof(page));
}

static efi_upper_page*find_page(efi_arm64_cpu_state*state,uint64_t virtual){
	for(list*node=hashmap_bucket(&state->upper_index,page_hash(virtual));node;node=list_next(node)){
		container_val(page,node,efi_upper_page,index_node);
		if(page->virtual==virtual)return page;
	}
	return NULL;
}

static int reserve_index(efi_arm64_cpu_state*state){
	hashmap*index=&state->upper_index;
	if(index->nbuckets&&!hashmap_should_grow(index))return 0;
	if(index->nbuckets>SIZE_MAX/2)return 0;
	size_t buckets=index->nbuckets?index->nbuckets*2:16;
	if(buckets>SIZE_MAX/sizeof(list*))return index->nbuckets?0:ENOMEM;
	size_t bytes=buckets*sizeof(list*);
	list**storage=mm_slab_alloc_flags(bytes,0);
	/* Keep a working index if growth cannot be funded without reclaiming
	 * memory while the domain/CPU mutexes are held. */
	if(!storage)return index->nbuckets?0:ENOMEM;
	memzero(storage,bytes);
	hashmap replacement={.buckets=storage,.nbuckets=buckets};
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	for(list*node=list_first(state->upper_pages);node;node=list_next(node)){
		container_val(page,node,efi_upper_page,node);
		page->index_node=(list){0};
		hashmap_add(&replacement,&page->index_node,page_hash(page->virtual));
	}
	list**previous=index->buckets;
	*index=replacement;
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	mm_slab_free(previous);
	return 0;
}

int efi_arm64_upper_map_locked(efi_arm64_cpu_state*state,uint64_t virtual,uint64_t physical,uint32_t permissions){
	if(!state->native_upper||!arm64_mmu_upper_address(virtual,PAGE_SIZE))return ENOTSUP;
	efi_upper_page*page=find_page(state,virtual);
	if(page&&page->active)return EEXIST;
	bool fresh=!page;
	if(fresh){
		page=mm_slab_alloc_flags(sizeof(*page),0);
		if(!page)return ENOMEM;
		memzero(page,sizeof(*page));
	}
	uint32_t source=0;
	size_t offset=0;
	mm_pinned_region*pin=efi_arm64_physical_pin(state,physical,&offset,&source);
	if(!pin){
		if(fresh)mm_slab_free(page);
		return EFAULT;
	}
	permissions&=source;
	memory_map_flags flags={.num=0};
	if(permissions&VM_READ)flags.num|=MEM_FLAG_READABLE;
	if(permissions&VM_WRITE)flags.num|=MEM_FLAG_WRITABLE;
	if(permissions&VM_EXEC)flags.num|=MEM_FLAG_EXECUTABLE;
	int error=0;
	/* Hardware cannot enforce write-only backing. Keep that uncommon case
	 * in the checked access path instead of granting an unintended read. */
	if((permissions&VM_WRITE)&&!(permissions&VM_READ))error=ENOTSUP;
	if(!error&&fresh)error=reserve_index(state);
	uintn_t irq_flags=spinlock_lock_irqsave(&state->translation_lock);
	if(!error)error=arm64_mmu_upper_map_page(
		state->native_upper,virtual,physical,(permissions&VM_EXEC)?MEM_USER_CODE:MEM_USER,flags
	);
	if(error){
		spinlock_unlock_irqrestore(&state->translation_lock,irq_flags);
		mm_pinned_unref(pin);
		if(fresh)mm_slab_free(page);
		return error;
	}
	mm_pinned_region*old=page->pin;
	page->virtual=virtual;
	page->permissions=permissions;
	page->offset=offset;
	page->pin=pin;
	page->active=true;
	if(fresh){
		list_obj_insert(&state->upper_pages,&page->node);
		hashmap_add(&state->upper_index,&page->index_node,page_hash(virtual));
	}
	spinlock_unlock_irqrestore(&state->translation_lock,irq_flags);
	mm_pinned_unref(old);
	return 0;
}

int efi_arm64_upper_invalidate_locked(efi_arm64_cpu_state*state){
	if(!state->native_upper)return state->upper_pages?EINVAL:0;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	int error=arm64_mmu_upper_invalidate(state->native_upper);
	if(!error)for(list*node=list_first(state->upper_pages);node;node=list_next(node)){
		container_val(page,node,efi_upper_page,node);
		page->active=false;
	}
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	return error;
}

int efi_arm64_upper_clear_locked(efi_arm64_cpu_state*state){
	if(!state->native_upper)return state->upper_pages?EINVAL:0;
	int error=arm64_mmu_upper_clear(state->native_upper);
	if(error)return error;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
		list*node=list_first(state->upper_pages);
		efi_upper_page*page=node?container_of(node,efi_upper_page,node):NULL;
		if(page){
			list_obj_strip(&state->upper_pages,&page->node);
			hashmap_del(&state->upper_index,&page->index_node,page_hash(page->virtual));
		}
		spinlock_unlock_irqrestore(&state->translation_lock,flags);
		if(!page)break;
		/* The bulk clear retired every hardware reference before any pin
		 * is released; readers retain their own independent backing pin. */
		mm_pinned_unref(page->pin);
		mm_slab_free(page);
	}
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	list**buckets=state->upper_index.buckets;
	state->upper_index=hashmap_initiator;
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	mm_slab_free(buckets);
	return error;
}

void efi_arm64_upper_release_locked(efi_arm64_cpu_state*state){
	/* Destruction also retires any leaf whose targeted unmap failed. */
	arm64_mmu_upper_destroy(state->native_upper);
	state->native_upper=NULL;
	while(state->upper_pages){
		container_val(page,list_first(state->upper_pages),efi_upper_page,node);
		list_obj_strip(&state->upper_pages,&page->node);
		hashmap_del(&state->upper_index,&page->index_node,page_hash(page->virtual));
		mm_pinned_unref(page->pin);
		mm_slab_free(page);
	}
	mm_slab_free(state->upper_index.buckets);
	state->upper_index=hashmap_initiator;
}

int efi_arm64_upper_fetch(efi_arm64_cpu_state*state,uint64_t address,uint32_t*instruction){
	mm_pinned_region*pin=NULL;
	uint64_t physical=0;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	efi_upper_page*page=NULL;
	if(state->native_active)page=find_page(state,round_down(address,PAGE_SIZE));
	if(page&&page->active&&(page->permissions&(VM_READ|VM_EXEC))==(VM_READ|VM_EXEC)){
		pin=mm_pinned_ref(page->pin);
		physical=mm_pinned_phys(pin)+page->offset+address-page->virtual;
	}
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	if(!pin)return EFAULT;
	int error=efi_arm64_physical_instruction(state,physical,instruction);
	mm_pinned_unref(pin);
	return error;
}
