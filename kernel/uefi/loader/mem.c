/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel UEFI Loader heap allocate
 *
 */

#define TAG "uefi-heap"
#include"uefi_loader.h"

bool uefi_loader_alloc_heap(efi_boot_services*bs,size_t require){
	char buff[64];
	size_t pages;
	efi_status status;
	efi_address out={.ptr=NULL};
	if(unlikely(!bs||require<MIN_MEMORY||!bs->alloc_pages))return false;
	while(true){
		pages=require/PAGE_SIZE;
		status=bs->alloc_pages(
			allocate_any_pages,
			efi_loader_data,
			pages,&out
		);
		if(!efi_error(status))break;
		log_debug(
			"uefi: allocate %"FMT_S" pages (%s) failed: %s",
			pages,readable_int(buff,require),efi_strerr
		);
		require/=2;
		if(require<MIN_MEMORY)break;
	}
	if(efi_error(status)||!out.ptr)return false;
	log_info(
		"uefi: allocated %"FMT_S" pages (%s) for heap",
		pages,readable_int(buff,require)
	);
	mm_add_heap("uefi-heap",out.uintn,require,MEM_FLAG_RWX);
	return true;
}

efi_boot_mem_map*uefi_get_memory_map(efi_boot_services*bs){
	efi_status status;
	efi_boot_mem_map*map=NULL;
	if(unlikely(!(map=zalloc(sizeof(efi_boot_mem_map)))))DONE(ENOMEM);
	map->desc_size=sizeof(efi_memory_descriptor);
	do{
		map->map_size+=map->desc_size;
		if(map->map)free(map->map);
		if(!(map->map=zalloc(map->map_size)))DONE(ENOMEM);
		status=bs->get_mem_map(
			&map->map_size,map->map,&map->map_key,
			&map->desc_size,&map->desc_ver
		);
	}while(status==efi_buffer_too_small);
	if(unlikely(efi_error(status)))DONE(EIO);
	if(unlikely(map->desc_size<sizeof(efi_memory_descriptor)))DONE(EINVAL);
	return map;
	done:
	uefi_free_memory_map(map);
	return NULL;
}

void uefi_free_memory_map(efi_boot_mem_map*map){
	if(unlikely(!map))return;
	if(map->map)free(map->map);
	free(map);
}