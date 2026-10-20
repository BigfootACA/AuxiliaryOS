/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/mm/page.h>

static uint64_t table_hash(uint64_t address){
	uint64_t page=address/PAGE_SIZE;
	return hash_bytes(&page,sizeof(page));
}

static efi_arm64_table_page*find_page(efi_arm64_cpu_state*state,uint64_t address){
	if(address&(PAGE_SIZE-1))return NULL;
	for(list*node=hashmap_bucket(&state->table_index,table_hash(address));node;node=list_next(node)){
		container_val(page,node,efi_arm64_table_page,node);
		if(page->physical==address)return page;
	}
	return NULL;
}

static int reserve_index(efi_arm64_cpu_state*state){
	hashmap*index=&state->table_index;
	if(state->table_available>SIZE_MAX-EFI_ARM64_TABLE_CHUNK_PAGES)return EOVERFLOW;
	size_t available=state->table_available+EFI_ARM64_TABLE_CHUNK_PAGES;
	if(index->count>SIZE_MAX-available)return EOVERFLOW;
	size_t needed=index->count+available;
	size_t buckets=index->nbuckets?:16;
	while(needed/buckets>=HASHMAP_LOAD){
		if(buckets>SIZE_MAX/2)return EOVERFLOW;
		buckets*=2;
	}
	if(index->nbuckets==buckets)return 0;
	if(buckets>SIZE_MAX/sizeof(list*))return EOVERFLOW;
	size_t bytes=buckets*sizeof(list*);
	list**storage=mm_slab_alloc_flags(bytes,0);
	/* Longer chains remain correct if optional growth cannot be funded. */
	if(!storage)return index->nbuckets?0:ENOMEM;
	memzero(storage,bytes);
	hashmap replacement={.buckets=storage,.nbuckets=buckets};
	for(list*node=list_first(state->chunks);node;node=list_next(node)){
		container_val(chunk,node,efi_arm64_table_chunk,node);
		for(unsigned index=0;index<chunk->used;index++){
			efi_arm64_table_page*page=&chunk->pages[index];
			page->node=(list){0};
			hashmap_add(&replacement,&page->node,table_hash(page->physical));
		}
	}
	mm_slab_free(index->buckets);
	*index=replacement;
	return 0;
}

int efi_arm64_table_grow(efi_arm64_cpu_state*state){
	if(state->sealed)return EAGAIN;
	int error=reserve_index(state);
	if(error)return error;
	efi_arm64_table_chunk*chunk=zalloc(sizeof(*chunk));
	if(!chunk)return ENOMEM;
	efi_status status=efi_domain_allocate_region(
		state->domain,efi_bs_data,EFI_ARM64_TABLE_CHUNK_PAGES*PAGE_SIZE,
		VM_READ,&chunk->region
	);
	if(status!=EFI_SUCCESS){
		free(chunk);
		return status==EFI_ABORTED?ECANCELED:ENOMEM;
	}
	list_obj_insert(&state->chunks,&chunk->node);
	state->table_available+=EFI_ARM64_TABLE_CHUNK_PAGES;
	return 0;
}

uint64_t*efi_arm64_table_pointer(efi_arm64_cpu_state*state,uint64_t address){
	efi_arm64_table_page*page=find_page(state,address);
	return page?page->data:NULL;
}

uint64_t efi_arm64_table_allocate(efi_arm64_cpu_state*state){
	for(list*node=list_first(state->chunks);node;node=list_next(node)){
		container_val(chunk,node,efi_arm64_table_chunk,node);
		if(chunk->used==EFI_ARM64_TABLE_CHUNK_PAGES)continue;
		size_t offset=(size_t)chunk->used*PAGE_SIZE;
		efi_arm64_table_page*page=&chunk->pages[chunk->used++];
		page->physical=mm_pinned_phys(chunk->region->memory)+offset;
		page->data=mm_pinned_data(chunk->region->memory)+offset;
		page->region=chunk->region;
		memzero(page->data,PAGE_SIZE);
		hashmap_add(&state->table_index,&page->node,table_hash(page->physical));
		state->table_available--;
		return page->physical;
	}
	return 0;
}

int efi_arm64_table_read_immutable_locked(void*context,uint64_t address,void*data,size_t size){
	efi_arm64_cpu_state*state=context;
	if(!state||!data||!size)return EFAULT;
	if(size==sizeof(uint64_t)&&!(address&(sizeof(uint64_t)-1))){
		efi_arm64_table_page*page=find_page(state,round_down(address,PAGE_SIZE));
		if(page&&page->region->prot==VM_READ){
			/* The owning attachment retains immutable table backing. Read the
			 * actual descriptor; writable customer roots use authorization below. */
			uint64_t*source=(void*)((uint8_t*)page->data+(address&(PAGE_SIZE-1)));
			uint64_t descriptor=__atomic_load_n(source,__ATOMIC_ACQUIRE);
			memcpy(data,&descriptor,sizeof(descriptor));
			return 0;
		}
	}
	return EFAULT;
}

int efi_arm64_table_read_locked(void*context,uint64_t address,void*data,size_t size){
	if(!context||!data||!size)return EFAULT;
	if(!efi_arm64_table_read_immutable_locked(context,address,data,size))return 0;
	return efi_arm64_physical_ops.read_authorized(context,address,data,size);
}

void efi_arm64_table_release(efi_arm64_cpu_state*state){
	while(state->chunks){
		container_val(chunk,list_first(state->chunks),efi_arm64_table_chunk,node);
		list_obj_strip(&state->chunks,&chunk->node);
		for(unsigned index=0;index<chunk->used;index++){
			efi_arm64_table_page*page=&chunk->pages[index];
			hashmap_del(&state->table_index,&page->node,table_hash(page->physical));
		}
		(void)efi_domain_release_region(state->domain,chunk->region);
		free(chunk);
	}
	hashmap_free(&state->table_index);
	state->table_available=0;
	state->root=0;
}
