/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"memory-arena.h"
#include"memory-views.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/memory.h>

bool efi_allocation_type_valid(efi_memory_type type){
	uint32_t value=(uint32_t)type;
	if(value>=efi_max_memory_type&&value<0x70000000U)return false;
	return type!=efi_conventional_memory&&type!=efi_persistent_memory;
}

uint32_t efi_allocation_prot(efi_memory_type type){
	uint32_t prot=VM_READ|VM_WRITE;
	if(type==efi_loader_code||type==efi_bs_code||type==efi_rs_code)prot|=VM_EXEC;
	return prot;
}

static size_t choose_free(const efi_arena_view*view,efi_allocate_type allocation,size_t pages,uintn_t limit){
	if(pages>view->pages||pages>*view->free_pages)return SIZE_MAX;
	uintn_t base=mm_pinned_phys(view->memory);
	if(allocation==allocate_max_address){
		for(size_t i=view->pages-pages+1;i;i--){
			size_t first=i-1;
			if(base+(first+pages)*PAGE_SIZE-1<=limit&&efi_arena_free_range(view,first,pages))return first;
		}
	}else{
		/* Skip occupied runs rather than rescanning each prefix of them. */
		size_t run=0;
		for(size_t i=0;i<view->pages;i++){
			if(efi_arena_record(view,i)->source!=EFI_ALLOCATION_FREE)run=0;
			else if(++run==pages)return i+1-pages;
		}
	}
	return SIZE_MAX;
}

void efi_allocation_publish_locked(
	const efi_arena_view*view,size_t first,size_t pages,
	efi_allocation_source source,efi_memory_type type,uint32_t prot
){
	efi_inventory_lock();
	for(size_t i=0;i<pages;i++)*efi_arena_record(view,first+i)=(efi_page_record){
		.source=source,
		.type=type,
		.prot=prot,
		.first=first,
		.length=pages,
	};
	efi_inventory_unlock();
	efi_domain_memory_reused_locked(view->domain,mm_pinned_phys(view->memory)+first*PAGE_SIZE,pages);
	*view->free_pages-=pages;
	if(view->extra)view->extra->retained=true;
	efi_domain_memory_changed_locked(view->domain,EFI_MEMORY_MAPPING_UPDATED);
}

efi_status efi_allocate_locked(
	efi_domain*domain,efi_allocate_type allocation,efi_memory_type type,size_t pages,
	efi_allocation_source source,uint32_t prot,uintn_t*address
){
	size_t first=SIZE_MAX;
	efi_arena_view view;
	uintn_t physical;
	int r;
	if(domain->state!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
	if(!pages||!address||(uint32_t)allocation>=allocate_max||!efi_allocation_type_valid(type))return EFI_INVALID_PARAMETER;
	if(prot&~(VM_READ|VM_WRITE|VM_EXEC))return EFI_INVALID_PARAMETER;
	if(pages>SIZE_MAX/PAGE_SIZE)return EFI_OUT_OF_RESOURCES;
	if(allocation==allocate_address){
		if(source!=EFI_ALLOCATION_PAGES)return EFI_INVALID_PARAMETER;
		return efi_allocate_address_locked(domain,type,pages,prot,*address);
	}
	efi_arena_primary(domain,&view);
	first=choose_free(&view,allocation,pages,*address);
	for(list*l=list_first(domain->arenas);first==SIZE_MAX&&l;l=list_next(l)){
		efi_arena_extra(domain,container_of(l,efi_memory_arena,node),&view);
		first=choose_free(&view,allocation,pages,*address);
	}
	if(first==SIZE_MAX){
		uint32_t maximum=source==EFI_ALLOCATION_OWNED?prot:EFI_PRIVATE_RAM_ACCESS;
		efi_status status=efi_arena_grow_locked(domain,allocation,pages,*address,prot,maximum,&view);
		if(status!=EFI_SUCCESS)return status;
		first=choose_free(&view,allocation,pages,*address);
		if(first==SIZE_MAX){
			efi_arenas_discard_empty_locked(domain);
			return EFI_OUT_OF_RESOURCES;
		}
	}
	physical=mm_pinned_phys(view.memory)+first*PAGE_SIZE;
	r=efi_domain_protect_views(domain,physical,pages,source,prot);
	if(r){
		efi_arenas_discard_empty_locked(domain);
		return EFI_OUT_OF_RESOURCES;
	}
	memzero((uint8_t*)mm_pinned_data(view.memory)+first*PAGE_SIZE,pages*PAGE_SIZE);
	efi_allocation_publish_locked(&view,first,pages,source,type,prot);
	*address=physical;
	return EFI_SUCCESS;
}

efi_status efi_domain_allocate_pages(efi_domain*domain,efi_allocate_type allocation,efi_memory_type type,size_t pages,uintn_t*address){
	efi_status status;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocation,type,pages,EFI_ALLOCATION_PAGES,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_owned(efi_domain*domain,efi_memory_type type,size_t pages,uint32_t prot,uintn_t*address){
	efi_status status;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_OWNED,prot,address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_image(efi_domain*domain,efi_memory_type type,size_t pages,uintn_t*address){
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	if(type!=efi_loader_code&&type!=efi_bs_code&&type!=efi_rs_code)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_IMAGE,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_allocate_pool(efi_domain*domain,efi_memory_type type,size_t size,uintn_t*address){
	efi_status status;
	size_t pages;
	if(!domain||!address)return EFI_INVALID_PARAMETER;
	if(size>SIZE_MAX-(PAGE_SIZE-1))return EFI_OUT_OF_RESOURCES;
	pages=(MAX(size,1)+PAGE_SIZE-1)/PAGE_SIZE;
	mutex_lock_uninterruptible(&domain->lock);
	status=efi_allocate_locked(domain,allocate_any_pages,type,pages,EFI_ALLOCATION_POOL,efi_allocation_prot(type),address);
	mutex_unlock(&domain->lock);
	return status;
}

static efi_status release_locked(efi_domain*domain,uintn_t address,size_t pages,efi_allocation_source source){
	efi_arena_view view;
	int r;
	if(domain->state!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
	if(!pages||address%PAGE_SIZE)return EFI_INVALID_PARAMETER;
	if(pages>SIZE_MAX/PAGE_SIZE||address>UINTN_MAX-pages*PAGE_SIZE)return EFI_NOT_FOUND;
	if(!efi_arena_find_locked(domain,address,&view))return EFI_NOT_FOUND;
	size_t first=(address-mm_pinned_phys(view.memory))/PAGE_SIZE;
	efi_page_record*record=efi_arena_record(&view,first);
	if(source!=EFI_ALLOCATION_PAGES){
		if(record->first!=first||record->length!=pages||pages>view.pages-first)return EFI_NOT_FOUND;
	}
	uintn_t end=address+pages*PAGE_SIZE;
	for(uintn_t cursor=address;cursor<end;){
		if(!efi_arena_find_locked(domain,cursor,&view))return EFI_NOT_FOUND;
		uintn_t base=mm_pinned_phys(view.memory),next=MIN(end,base+view.pages*PAGE_SIZE);
		size_t offset=(cursor-base)/PAGE_SIZE,count=(next-cursor)/PAGE_SIZE;
		for(size_t i=0;i<count;i++){
			efi_allocation_source actual=efi_arena_record(&view,offset+i)->source;
			if(actual!=source&&!(source==EFI_ALLOCATION_OWNED&&actual==EFI_ALLOCATION_IMAGE))return EFI_NOT_FOUND;
		}
		cursor=next;
	}
	/* FreePages changes allocation ownership, not the existence of RAM.
	 * Keep conventional physical contents and identity access until Runtime
	 * destruction; firmware/loader table cleanup may still walk that storage. */
	if((r=efi_domain_protect_views(domain,address,pages,EFI_ALLOCATION_FREE,EFI_PRIVATE_RAM_ACCESS)))return EFI_OUT_OF_RESOURCES;
	for(uintn_t cursor=address;cursor<end;){
		(void)efi_arena_find_locked(domain,cursor,&view);
		uintn_t base=mm_pinned_phys(view.memory),next=MIN(end,base+view.pages*PAGE_SIZE);
		size_t offset=(cursor-base)/PAGE_SIZE,count=(next-cursor)/PAGE_SIZE;
		efi_inventory_lock();
		for(size_t i=0;i<count;i++)*efi_arena_record(&view,offset+i)=(efi_page_record){0};
		efi_inventory_unlock();
		*view.free_pages+=count;
		cursor=next;
	}
	efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
	return EFI_SUCCESS;
}

efi_status efi_domain_free_pages(efi_domain*domain,uintn_t address,size_t pages){
	efi_status status;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	status=release_locked(domain,address,pages,EFI_ALLOCATION_PAGES);
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_free_owned(efi_domain*domain,uintn_t address,size_t pages){
	return efi_protocol_free_owned_guarded(domain,address,pages);
}

efi_status efi_release_owned_locked(efi_domain*domain,uintn_t address,size_t pages){
	return release_locked(domain,address,pages,EFI_ALLOCATION_OWNED);
}

efi_status efi_domain_free_pool(efi_domain*domain,uintn_t address){
	efi_status status=EFI_INVALID_PARAMETER;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	efi_page_record*record=efi_pool_record_locked(domain,address);
	if(record)status=release_locked(domain,address,record->length,EFI_ALLOCATION_POOL);
done:
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_pool_extent(efi_domain*domain,uintn_t address,size_t*size){
	if(!domain||!size)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else{
		efi_page_record*record=efi_pool_record_locked(domain,address);
		if(record){
			*size=record->length*PAGE_SIZE;
			status=EFI_SUCCESS;
		}
	}
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_consume_pool(efi_domain*domain,uintn_t address,void*buffer,size_t size){
	if(!domain||(!buffer&&size))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_INVALID_PARAMETER;
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	efi_page_record*record=efi_pool_record_locked(domain,address);
	if(!record)goto done;
	if(size>record->length*PAGE_SIZE)goto done;
	/* This API consumes a proven physical AllocatePool object, not a
	 * caller's virtual alias. Preserve that distinction under guest MMU. */
	if(size)memcpy(buffer,(void*)mm_phys_to_virt(address),size);
	status=release_locked(domain,address,record->length,EFI_ALLOCATION_POOL);
done:
	mutex_unlock(&domain->lock);
	return status;
}

efi_status efi_domain_protect_owned_locked(efi_domain*domain,uintn_t address,size_t pages,efi_memory_type type,uint32_t prot){
	efi_status status=EFI_SUCCESS;
	efi_arena_view view;
	size_t first;
	if(!domain||!pages||address%PAGE_SIZE||!efi_allocation_type_valid(type)||(prot&~(VM_READ|VM_WRITE|VM_EXEC)))return EFI_INVALID_PARAMETER;
	if(domain->state!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_arena_find_locked(domain,address,&view)){
		status=EFI_NOT_FOUND;
		goto done;
	}
	first=(address-mm_pinned_phys(view.memory))/PAGE_SIZE;
	if(pages>view.pages-first){
		status=EFI_NOT_FOUND;
		goto done;
	}
	for(size_t i=0;i<pages;i++){
		efi_page_record*record=efi_arena_record(&view,first+i);
		if(record->source!=EFI_ALLOCATION_OWNED&&record->source!=EFI_ALLOCATION_IMAGE){
			status=EFI_NOT_FOUND;
			goto done;
		}
		if(record->source==EFI_ALLOCATION_IMAGE&&record->type!=type){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	if(efi_domain_protect_owned_views(&view,first,pages,prot)){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	efi_inventory_lock();
	for(size_t i=0;i<pages;i++){
		efi_arena_record(&view,first+i)->type=type;
		efi_arena_record(&view,first+i)->prot=prot;
	}
	efi_inventory_unlock();
	efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
done:
	return status;
}

efi_status efi_domain_protect_owned(efi_domain*domain,uintn_t address,size_t pages,efi_memory_type type,uint32_t prot){
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=efi_domain_protect_owned_locked(domain,address,pages,type,prot);
	mutex_unlock(&domain->lock);
	return status;
}
