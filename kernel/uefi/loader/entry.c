/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel UEFI loader entrypoint
 *
 */

#define TAG "uefi"
#include"uefi_loader.h"

static size_t map_calc_mem(efi_boot_mem_map*map){
	size_t mem=0;
	efi_memory_descriptor*d;
	FOREACH_MAP(d,map)switch(d->type){
		case efi_loader_code:
		case efi_loader_data:
		case efi_bs_code:
		case efi_bs_data:
		case efi_conventional_memory:
		case efi_acpi_reclaim_memory:
		case efi_persistent_memory:
			mem+=d->pages*PAGE_SIZE;
		break;
		default:;
	}
	return mem;
}



static int invoke_kernel(efi_handle ih,efi_system_table*st){
	size_t mem;
	char buff[32];
	void*ptr=NULL;
	efi_status s;
	efi_boot_mem_map*map;
	map=uefi_get_memory_map(st->boot_services);
	if(unlikely(!map))return -1;
	mem=map_calc_mem(map);
	log_info("UEFI Memory size: %"FMT_S" bytes (%s)",mem,readable_int(buff,mem));
	PANIC_IF(mem<=MIN_MEMORY,"Memory too small to run kernel");
	s=st->boot_services->alloc_pool(efi_loader_data,map->map_size,&ptr);
	PANIC_IF(efi_error(s)||!ptr,"Allocate loader data failed");
	memcpy(ptr,map->map,map->map_size);
	free(map->map);
	map->map=ptr;
	PANIC_IF(!uefi_loader_prepare_fdt(fdt_phy_address,st,map),"Prepare fdt failed");
	uefi_loader_stop_pci(st);
	log_info("prepare platform for jump to kernel");
	st->boot_services->exit_boot_services(ih,map->map_key);
	log_unregister_flush_cb_by_name("uefi-stdout");
	size_t kl=(void*)&kernel_end-(void*)&kernel_start;
	cache_inv_data(&kernel_start,kl);
	cache_inv_ins(&kernel_start,kl);
	log_reset();
	mm_phy_map_reset();
	free(map);
	// the kernel re-initializes its own heap, do not inherit ours
	mm_early_reset();
	
	efi_jump_kernel();
	panic("Kernel should not return");
}

efi_status efi_main(efi_handle ih,efi_system_table*st){
	char*buff;
	if(unlikely(!ih))return efi_invalid_parameter;
	if(unlikely(!efi_check_st(st)))return efi_invalid_parameter;
	if(unlikely(!efi_check_bs(st->boot_services)))return efi_invalid_parameter;
	if(unlikely(!efi_check_rt(st->runtime_services)))return efi_invalid_parameter;
	mm_heap_init();
	log_info("Booting kernel via UEFI Loader");
	log_info("kernel load at 0x%"FMT_HN,(uintn_t)&kernel_start);
	uefi_loader_output_register(st->con_stdout,"uefi-stdout",LOG_ALL);
	if(unlikely(!uefi_loader_alloc_heap(st->boot_services,SIZE_128MB)))
		log_warn("allocate heap failed");
	log_info(
		"version %d.%d (0x%08x)",
		st->header.rev_major,
                st->header.rev_minor,
		st->header.revision
	);
	if(likely((buff=ustr2astra(st->firmware_vendor)))){
		log_info("firmware vendor: %s",buff);
		free(buff);
	}
	log_info("firmware revision: 0x%08x",st->firmware_revision);
	if(unlikely(!uefi_loader_parse_image(ih,st)))return efi_load_error;
	if(unlikely(!uefi_loader_proc_fdt(st)))return efi_load_error;
	// optional: a boot with no initramfs falls back to the built in root
	if(!uefi_loader_load_initrd(st,fdt_phy_address))
		log_info("no initramfs loaded");
	uefi_loader_find_efifb(st);
	invoke_kernel(ih,st);
	return efi_not_started;
}
