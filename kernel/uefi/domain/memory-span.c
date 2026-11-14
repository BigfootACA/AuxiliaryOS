/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-arena.h"
#include<kernel/mm/memory.h>

typedef struct efi_allocation_fragment{
	list node;
	efi_arena_view view;
	uintn_t address;
	size_t first;
	size_t pages;
	bool mapped;
}efi_allocation_fragment;

static uintn_t next_arena(efi_domain*domain,uintn_t address,uintn_t end){
	uintn_t primary=mm_pinned_phys(domain->memory);
	if(primary>address)end=MIN(end,primary);
	for(list*l=list_first(domain->arenas);l;l=list_next(l)){
		container_val(arena,l,efi_memory_arena,node);
		uintn_t base=mm_pinned_phys(arena->memory);
		if(base>address)end=MIN(end,base);
	}
	return end;
}

efi_status efi_allocate_address_locked(efi_domain*domain,efi_memory_type type,size_t pages,uint32_t prot,uintn_t address){
	if(address%PAGE_SIZE)return EFI_NOT_FOUND;
	if(pages>SIZE_MAX/PAGE_SIZE||address>UINTN_MAX-pages*PAGE_SIZE)return EFI_OUT_OF_RESOURCES;
	uintn_t cursor=address,end=address+pages*PAGE_SIZE;
	list*fragments=NULL;
	efi_status status=EFI_SUCCESS;
	while(cursor<end){
		efi_arena_view view;
		if(!efi_arena_find_locked(domain,cursor,&view)){
			uintn_t next=next_arena(domain,cursor,end);
			status=efi_arena_grow_locked(domain,allocate_address,(next-cursor)/PAGE_SIZE,cursor,prot,VM_READ|VM_WRITE|VM_EXEC,&view);
			if(status!=EFI_SUCCESS)break;
		}
		uintn_t base=mm_pinned_phys(view.memory),next=MIN(end,base+view.pages*PAGE_SIZE);
		size_t first=(cursor-base)/PAGE_SIZE,count=(next-cursor)/PAGE_SIZE;
		if(!count||!efi_arena_free_range(&view,first,count)){
			status=EFI_NOT_FOUND;
			break;
		}
		efi_allocation_fragment*fragment=mm_slab_alloc_flags(sizeof(*fragment),0);
		if(!fragment){
			status=EFI_OUT_OF_RESOURCES;
			break;
		}
		*fragment=(efi_allocation_fragment){
			.view=view,
			.address=cursor,
			.first=first,
			.pages=count,
		};
		list_obj_add(&fragments,&fragment->node);
		cursor=next;
	}
	if(status==EFI_SUCCESS)for(list*l=list_first(fragments);l;l=list_next(l)){
		container_val(fragment,l,efi_allocation_fragment,node);
		int r=mm_protect_pinned(domain->mm,fragment->address,fragment->pages*PAGE_SIZE,prot);
		if(r){
			status=EFI_OUT_OF_RESOURCES;
			break;
		}
		fragment->mapped=true;
	}
	if(status==EFI_SUCCESS)for(list*l=list_first(fragments);l;l=list_next(l)){
		container_val(fragment,l,efi_allocation_fragment,node);
		memzero((void*)mm_phys_to_virt(fragment->address),fragment->pages*PAGE_SIZE);
		efi_allocation_publish_locked(&fragment->view,fragment->first,fragment->pages,EFI_ALLOCATION_PAGES,type,prot);
	}
	while(fragments){
		container_val(fragment,list_first(fragments),efi_allocation_fragment,node);
		list_obj_strip(&fragments,&fragment->node);
		if(status!=EFI_SUCCESS&&fragment->mapped){
			(void)mm_protect_pinned(domain->mm,fragment->address,fragment->pages*PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC);
			efi_domain_memory_changed_locked(domain,EFI_MEMORY_MAPPING_UPDATED);
		}
		mm_slab_free(fragment);
	}
	if(status!=EFI_SUCCESS)efi_arenas_discard_empty_locked(domain);
	return status;
}
