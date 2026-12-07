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
#include<libfdt.h>
#include<kernel/video/color.h>
#include <kernel/core/boot-trace.h>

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

#define EFI_MMAP_SLACK_DESCRIPTORS 32

/*
 * Move the handoff memory map out of the loader's private early heap and into
 * firmware-owned loader data, with enough room for the descriptors introduced
 * by allocating the buffer itself. The final map key is intentionally fetched
 * later, after every other boot-service operation has finished.
 */
static efi_status preserve_memory_map(
	efi_boot_services*bs,efi_boot_mem_map*map
){
	efi_status status;
	uintn_t need,size,slack;
	void*ptr;
	if(unlikely(!bs||!map||!map->map||!map->desc_size))return efi_invalid_parameter;
	need=map->map_size;
	free(map->map);
	map->map=NULL;
	for(;;){
		if(unlikely(map->desc_size>UINTN_MAX/EFI_MMAP_SLACK_DESCRIPTORS))
			return efi_out_of_resources;
		slack=map->desc_size*EFI_MMAP_SLACK_DESCRIPTORS;
		if(unlikely(need>UINTN_MAX-slack))return efi_out_of_resources;
		size=need+slack,ptr=NULL;
		status=bs->alloc_pool(efi_loader_data,size,&ptr);
		if(unlikely(efi_error(status)))return status;
		if(unlikely(!ptr))return efi_out_of_resources;
		map->map=ptr,map->buff_size=size,map->map_size=size;
		status=bs->get_mem_map(
			&map->map_size,map->map,&map->map_key,
			&map->desc_size,&map->desc_ver
		);
		if(status!=efi_buffer_too_small)return status;
		need=map->map_size;
		bs->free_pool(map->map);
		map->map=NULL,map->buff_size=0;
	}
}

/* No boot-service call other than GetMemoryMap may sit between this and EBS. */
static efi_status exit_boot_services(
	efi_handle ih,efi_system_table*st,efi_boot_mem_map*map
){
	efi_status status=efi_invalid_parameter;
	for(unsigned attempt=0;attempt<2;attempt++){
		map->map_size=map->buff_size;
		status=st->boot_services->get_mem_map(
			&map->map_size,map->map,&map->map_key,
			&map->desc_size,&map->desc_ver
		);
		if(unlikely(efi_error(status)))return status;
		if(unlikely(!uefi_loader_prepare_fdt(fdt_phy_address,st,map)))
			return efi_load_error;
		status=st->boot_services->exit_boot_services(ih,map->map_key);
		if(status!=efi_invalid_parameter)return status;
	}
	return status;
}



static int invoke_kernel(efi_handle ih,efi_system_table*st){
	size_t mem;
	char buff[32];
	efi_status s;
	efi_boot_mem_map*map;
	map=uefi_get_memory_map(st->boot_services);
	if(unlikely(!map))return -1;
	mem=map_calc_mem(map);
	log_info("UEFI Memory size: %"FMT_S" bytes (%s)",mem,readable_int(buff,mem));
	PANIC_IF(mem<=MIN_MEMORY,"Memory too small to run kernel");
	log_info("prepare platform for jump to kernel");
	/* Disconnect firmware drivers and flush their queues before disabling bus mastering. */
	log_unregister_flush_cb_by_name("uefi-stdout");
	uefi_loader_save_network(st);
	s=uefi_loader_prepare_pci(st);
	PANIC_IF(efi_error(s),"Cannot prepare PCI DMA shutdown: %s",efi_status_to_string(s));
	s=preserve_memory_map(st->boot_services,map);
	PANIC_IF(efi_error(s),"Preserve UEFI memory map failed: %s",efi_status_to_string(s));
	s=exit_boot_services(ih,st,map);
	if(unlikely(efi_error(s)))return -1;
	PANIC_IF(!uefi_loader_stop_pci(), "Cannot stop PCI DMA after firmware exit");
	/* Firmware wrote these outside the image through its cacheable mappings.
	 * The new kernel imports the memory map through a noncacheable alias. */
	cache_wb_inv_data(map->map,map->map_size);
	cache_wb_inv_data(fdt_phy_address,fdt_totalsize(fdt_phy_address));
	void*initrd=NULL;
	size_t initrd_size=0;
	if(fdt_get_initrd(fdt_phy_address,&initrd,&initrd_size)&&initrd&&initrd_size)
		cache_wb_inv_data(initrd,initrd_size);
	log_reset();
	mm_phy_map_reset();
	free(map);
	// the kernel re-initializes its own heap, do not inherit ours
	color_convertor_reset();
	mm_early_reset();
	size_t kl=(void*)&kernel_end-(void*)&kernel_start;
	/* No C code may dirty image state after this cache handoff. */
	cache_wb_inv_data(&kernel_start,kl);
	cache_inv_ins(&kernel_start,kl);
	
	efi_jump_kernel();
	panic("Kernel should not return");
}

efi_status efi_main(efi_handle ih,efi_system_table*st){
	char*buff;
	efi_status status;
	if(unlikely(!ih))return efi_invalid_parameter;
	if((status=efi_validate_boot_tables(st))!=EFI_SUCCESS)return status;
	#if defined(__x86_64__)
	if(x86_smp_prepare(st))return efi_out_of_resources;
	#endif
	mm_heap_init();
	log_info("Booting kernel via UEFI Loader");
	log_info("kernel load at 0x%"FMT_HN,(uintn_t)&kernel_start);
	uefi_loader_output_register(st->con_stdout,"uefi-stdout",LOG_ALL);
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
	uefi_loader_dump_cfg_tables(st);
	if(unlikely(!uefi_loader_parse_image(ih,st)))return efi_load_error;
	if(unlikely(!uefi_loader_proc_fdt(st)))return efi_load_error;
	boot_trace_init(fdt_phy_address);
	// optional: a boot with no initramfs falls back to the built in root
	status=uefi_loader_load_initrd(st,fdt_phy_address);
	if(status==efi_not_found)
		log_info("no initramfs loaded");
	else if(status!=EFI_SUCCESS)return status;
	uefi_loader_find_efifb(st);
	uefi_loader_draw_logo(st);
	if(unlikely(invoke_kernel(ih,st)!=0))return efi_load_error;
	return efi_not_started;
}
