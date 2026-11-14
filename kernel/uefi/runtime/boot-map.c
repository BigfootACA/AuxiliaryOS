/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<stdint.h>
#include<limits.h>
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-rt.h>

/* Bound the untrusted handoff's mapping size and validation work. */
#define EFI_BOOT_MAP_MAX_SIZE 0x100000U
#define EFI_BOOT_MAP_MAX_ENTRIES 4096U

bool efi_boot_mem_map_layout_valid(const efi_boot_mem_map*map){
	return map&&map->map&&!((uintptr_t)map->map%_Alignof(efi_memory_descriptor))&&
		map->desc_ver==1&&map->map_size<=EFI_BOOT_MAP_MAX_SIZE&&
		map->desc_size>=sizeof(efi_memory_descriptor)&&
		!(map->desc_size%_Alignof(efi_memory_descriptor))&&
		map->map_size>=map->desc_size&&!(map->map_size%map->desc_size)&&
		map->map_size/map->desc_size<=EFI_BOOT_MAP_MAX_ENTRIES&&
		map->map_size<=UINTN_MAX-(uintptr_t)map->map;
}

bool efi_boot_mem_map_valid(const efi_boot_mem_map*map){
	if(!efi_boot_mem_map_layout_valid(map))return false;
	size_t count=map->map_size/map->desc_size;
	for(size_t i=0;i<count;i++){
		const efi_memory_descriptor*d=(void*)((uint8_t*)map->map+i*map->desc_size);
		uint64_t base=d->physical_start.uintn;
		if(d->type>=efi_max_memory_type||!base||base%PAGE_SIZE||!d->pages||d->pages>UINT64_MAX/PAGE_SIZE)return false;
		uint64_t size=d->pages*PAGE_SIZE;
		if(base>PHY_ADDR_MAX||size>PHY_ADDR_MAX-base||size>UINTN_MAX-base)return false;
		for(size_t j=0;j<i;j++){
			const efi_memory_descriptor*other=(void*)((uint8_t*)map->map+j*map->desc_size);
			uint64_t low=other->physical_start.uintn,end=low+other->pages*PAGE_SIZE;
			if(base<end&&low<base+size)return false;
		}
	}
	return true;
}
