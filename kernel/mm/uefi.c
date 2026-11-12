/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Scan physical memory from UEFI runtime
 *
 */

#define TAG "mm-uefi"
#include<libfdt.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<efi/efi_spec.h>
#include<efi/efi_string.h>
#include<efi/memory-policy.h>
#include<readable.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>

static void dump_item(efi_memory_descriptor*d){
	char buff[64];
	log_verbose(
		"type %-24s "
		"start 0x%012"FMT_HN" "
		"pages 0x%012"FMT_H64" "
		"flags 0x%016"FMT_H64" "
		"(%s)",
		efi_memory_type_to_string(d->type),
		d->physical_start.uintn,d->pages,d->attribute,
		readable_int(buff,d->pages*PAGE_SIZE)
	);
}

static void convert_attr(uint64_t attr,memory_map_bits*b){
	/* GetMemoryMap reports cache capabilities; prefer writeback RAM. */
	if (!has_flag(attr, EFI_MEMORY_WB)) {
		if (has_flag(attr, EFI_MEMORY_WT))
			b->write_through = true;
		else if (attr & (EFI_MEMORY_UC | EFI_MEMORY_UCE | EFI_MEMORY_WC))
			b->uncached = true;
	}
	if(has_flag(attr,EFI_MEMORY_UCE))b->exported=true;
	if(has_flag(attr,EFI_MEMORY_RP))b->readable=false;
	if(has_flag(attr,EFI_MEMORY_XP))b->executable=false;
	if(has_flag(attr,EFI_MEMORY_RO))b->readable=true,b->writable=false;
	if(has_flag(attr,EFI_MEMORY_NV))b->persistable=true;
}

static bool convert_type(efi_memory_type type,mem_type*out,char**tag){
	switch(type){
		case efi_reserved_memory_type:
		case efi_unusable_memory:*out=MEM_RESERVED,*tag="uefi-resv";return true;
		case efi_rs_code:
		case efi_rs_data:*out=MEM_FIRMWARE,*tag="uefi-runtime";return true;
		case efi_pal_code:*out=MEM_FIRMWARE,*tag="uefi-pal";return true;
		case efi_persistent_memory:*out=MEM_FIRMWARE,*tag="uefi-persistent";return true;
		case efi_bs_code:
		case efi_bs_data:
		case efi_loader_code:
		case efi_loader_data:
		case efi_conventional_memory:*out=MEM_AVAILABLE,*tag="uefi-conv";return true;
		case efi_acpi_reclaim_memory:
		case efi_acpi_memory_nvs:*out=MEM_FIRMWARE,*tag="uefi-acpi";return true;
		case efi_mmio:
		case efi_mmio_port_space:*out=MEM_MMIO,*tag="uefi-mmio";return true;
		default:return false;
	}
}

void mm_scan_memory_uefi(void){
	char*tag;
	efi_memory_descriptor*d;
	memory_map map;
	uint32_t stopped=0;
	int chosen=fdt_address?fdt_path_offset(fdt_address,"/chosen"):-1;
	if(chosen>=0)(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped);
	bool expected=efi_rt.map_expected||(chosen>=0&&
		fdt_getprop(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",NULL));
	bool pending=expected&&stopped!=1;
	if(pending){
		mm_phy_map_require_complete();
		PANIC_IF(!efi_rt.map_valid||!efi_rt.map.map,
			"PCI DMA not stopped: EFI memory map unavailable; refusing DT memory fallback");
	}
	if(unlikely(!efi_rt.map.map))return;
	FOREACH_MAP(d,&efi_rt.map){
		if(d->pages<=0)continue;
		dump_item(d);
		memzero(&map,sizeof(map));
		map.size=d->pages*PAGE_SIZE;
		map.base=d->physical_start.uintn;
		map.flags.num=MEM_FLAG_RWX;
		convert_attr(d->attribute,&map.flags.bits);
		tag="uefi-mem";
		if(!convert_type(d->type,&map.type,&tag)){
			if(!pending)continue;
			map.type=MEM_RESERVED;
		}
		if(efi_memory_keep_dma(d->type,stopped==1))map.type=MEM_RESERVED,tag="uefi-dma";
		strncpy(map.name,tag,sizeof(map.name)-1);
		int r=mm_add_phy_mem(&map);
		PANIC_IF(pending&&r,"PCI DMA not stopped: cannot import EFI memory reservation (%d)",r);
	}
	if(pending)mm_phy_map_sort();
}

bool mm_uefi_loader_data_range(uintn_t base,size_t size){
	uint32_t stopped=0;
	int chosen=fdt_address?fdt_path_offset(fdt_address,"/chosen"):-1;
	if(chosen>=0)(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped);
	if(stopped==1||!efi_rt.map_valid||!size||size>UINTN_MAX-base)return false;
	uintn_t end=base+size;
	while(base<end){
		uintn_t next=base;
		efi_memory_descriptor*d;
		FOREACH_MAP(d,&efi_rt.map){
			uintn_t start=d->physical_start.uintn;
			if(d->type==efi_loader_data&&start<=base&&d->pages<=UINTN_MAX/PAGE_SIZE&&
				d->pages*PAGE_SIZE<=UINTN_MAX-start&&start+d->pages*PAGE_SIZE>next)
				next=start+d->pages*PAGE_SIZE;
		}
		if(next==base)return false;
		base=next;
	}
	return true;
}
