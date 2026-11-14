/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory-views.h"

int efi_domain_map_views(efi_domain*domain,mm_pinned_region*memory,uint32_t prot,uint32_t maximum){
	uintn_t address=mm_pinned_phys(memory);
	size_t size=mm_pinned_size(memory);
	const mm_pinned_view views[]={
		{.mm=domain->mm,.address=address,.size=size,.memory=memory,.prot=prot},
		{.mm=domain->physical_mm,.address=address,.size=size,.memory=memory,.prot=maximum},
	};
	return mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_MAP);
}

int efi_domain_unmap_views(efi_domain*domain,mm_pinned_region*memory){
	uintn_t address=mm_pinned_phys(memory);
	size_t size=mm_pinned_size(memory);
	const mm_pinned_view views[]={
		{.mm=domain->mm,.address=address,.size=size},
		{.mm=domain->physical_mm,.address=address,.size=size},
	};
	return mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_UNMAP);
}

int efi_domain_protect_views(efi_domain*domain,uintn_t address,size_t pages,efi_allocation_source source,uint32_t prot){
	uint32_t maximum=source==EFI_ALLOCATION_OWNED?prot:EFI_PRIVATE_RAM_ACCESS;
	const mm_pinned_view views[]={
		{.mm=domain->mm,.address=address,.size=pages*PAGE_SIZE,.prot=prot},
		{.mm=domain->physical_mm,.address=address,.size=pages*PAGE_SIZE,.prot=maximum},
	};
	return mm_pinned_views_apply(views,ARRAY_SIZE(views),MM_PINNED_VIEWS_PROTECT);
}

int efi_domain_protect_owned_views(const efi_arena_view*arena,size_t first,size_t pages,uint32_t prot){
	if(!pages||first>arena->pages||pages>arena->pages-first)return EINVAL;
	efi_domain*domain=arena->domain;
	size_t count=1;
	for(size_t offset=0;offset<pages;){
		efi_allocation_source source=efi_arena_record(arena,first+offset)->source;
		size_t end=offset+1;
		while(end<pages&&efi_arena_record(arena,first+end)->source==source)end++;
		if(source==EFI_ALLOCATION_OWNED)count++;
		offset=end;
	}
	if(count>SIZE_MAX/sizeof(mm_pinned_view))return EOVERFLOW;
	mm_pinned_view local[2],*views=local;
	if(count>ARRAY_SIZE(local)&&!(views=mm_slab_alloc_flags(count*sizeof(*views),0)))return ENOMEM;
	uintn_t address=mm_pinned_phys(arena->memory)+first*PAGE_SIZE;
	views[0]=(mm_pinned_view){.mm=domain->mm,.address=address,.size=pages*PAGE_SIZE,.prot=prot};
	size_t used=1;
	for(size_t offset=0;offset<pages;){
		efi_allocation_source source=efi_arena_record(arena,first+offset)->source;
		size_t end=offset+1;
		while(end<pages&&efi_arena_record(arena,first+end)->source==source)end++;
		if(source==EFI_ALLOCATION_OWNED)views[used++]=(mm_pinned_view){
			.mm=domain->physical_mm,
			.address=address+offset*PAGE_SIZE,
			.size=(end-offset)*PAGE_SIZE,
			.prot=prot,
		};
		offset=end;
	}
	int error=mm_pinned_views_apply(views,used,MM_PINNED_VIEWS_PROTECT);
	if(views!=local)mm_slab_free(views);
	return error;
}
