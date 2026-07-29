/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel UEFI Loader memory map handling
 *
 */

#define TAG "uefi-mem"
#include"uefi_loader.h"

// only this file ever releases one, so it is not part of the loader's api
static void uefi_free_memory_map(efi_boot_mem_map*map){
	if(unlikely(!map))return;
	if(map->map)free(map->map);
	free(map);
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
