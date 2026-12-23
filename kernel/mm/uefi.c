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
#include<kernel/mm/inventory.h>
#include<kernel/core/sections.h>

extern bool efi_runtime_get_capacity_extra(const memory_map**extra,
	size_t*count);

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

static bool efi_memory_is_ram(efi_memory_type type){
	mem_type mapped;
	char*tag=NULL;
	return convert_type(type,&mapped,&tag)&&mapped==MEM_AVAILABLE;
}

/*
 * The loader places the kernel image in loader memory, so keeping that memory
 * reserved against live DMA must not cover the image itself. A reservation
 * outranks MEM_KERNEL in the physical map, and the identity map that secondary
 * CPUs execute from while they enable their MMU is built from that map: with
 * the image reserved it is mapped non-executable and the CPU dies on its first
 * fetch. The image is never handed to the allocator, so nothing is exposed.
 */
static bool kernel_image_range(uint64_t*start,uint64_t*end){
	uint64_t base=(uintn_t)image_phy_start;
	if(!base||(uintn_t)&kernel_end<=(uintn_t)&kernel_start)return false;
	*start=round_down(base,PAGE_SIZE);
	*end=round_up(base+((uintn_t)&kernel_end-(uintn_t)&kernel_start),PAGE_SIZE);
	return true;
}

static int add_phy_range(memory_map*item){
	int r=mm_add_phy_mem(item);
	if(r==EEXIST)log_debug(
		"duplicate UEFI physical range %.40s at 0x%"FMT_H64" size 0x%"FMT_H64,
		item->name,item->base,item->size);
	return r==EEXIST?0:r;
}

static int reserve_dma(const memory_map*item,uint64_t base,uint64_t size){
	memory_map part=*item;
	part.base=base,part.size=size,part.type=MEM_RESERVED;
	memzero(part.name,sizeof(part.name));
	strncpy(part.name,"uefi-dma",sizeof(part.name)-1);
	return add_phy_range(&part);
}

/* Reserve a loader or boot-services range, except where the kernel image sits. */
static int add_dma_reservation(const memory_map*item){
	int r;
	memory_map part=*item;
	uint64_t start,end,last=item->base+item->size;
	if(!kernel_image_range(&start,&end)||start>=last||end<=item->base)
		return reserve_dma(item,item->base,item->size);
	if(start>item->base&&(r=reserve_dma(item,item->base,start-item->base)))return r;
	if(end<last&&(r=reserve_dma(item,end,last-end)))return r;
	part.base=MAX(item->base,start);
	part.size=MIN(last,end)-part.base;
	return add_phy_range(&part);
}

static void capacity_dma_part(memory_map*part,uint64_t base,uint64_t size){
	part->base=base,part->size=size,part->type=MEM_RESERVED;
	memzero(part->name,sizeof(part->name));
	strncpy(part->name,"uefi-dma",sizeof(part->name)-1);
}

static bool capacity_dma_reservation(memory_map*entries,size_t*count,
	const memory_map*item){
	memory_map part=*item;
	uint64_t start,end,last=item->base+item->size;
	if(!kernel_image_range(&start,&end)||start>=last||end<=item->base){
		capacity_dma_part(&part,item->base,item->size);
		return mm_phy_map_try_insert(entries,count,MEM_MAP_MAX,
			&part,false)==0;
	}
	if(start>item->base){
		capacity_dma_part(&part,item->base,start-item->base);
		if(mm_phy_map_try_insert(entries,count,MEM_MAP_MAX,
			&part,false)!=0)return false;
	}
	part=*item;
	part.base=MAX(item->base,start);
	part.size=MIN(last,end)-part.base;
	if(mm_phy_map_try_insert(entries,count,MEM_MAP_MAX,
		&part,false)!=0)return false;
	if(end<last){
		capacity_dma_part(&part,end,last-end);
		if(mm_phy_map_try_insert(entries,count,MEM_MAP_MAX,
			&part,false)!=0)return false;
	}
	return true;
}

/* Check the same physical-map insertions the real scan will perform. */
bool mm_uefi_map_capacity(const efi_boot_mem_map*source,bool stopped,
	const memory_map*extra,size_t extra_count){
	static memory_map entries[MEM_MAP_MAX];
	efi_memory_descriptor*d;
	size_t count;
	if(!source||mm_inventory_copy_map(entries,ARRAY_SIZE(entries),&count))return false;
	for(size_t i=0;i<extra_count;i++){
		bool fatal;
		if(mm_test_phy_mem_validation(&extra[i],false,&fatal))return false;
		if(mm_phy_map_try_insert(entries,&count,MEM_MAP_MAX,
			&extra[i],false)!=0)return false;
	}
	FOREACH_MAP(d,source){
		memory_map item;
		char*tag;
		if(!d->pages)continue;
		memzero(&item,sizeof(item));
		item.size=d->pages*PAGE_SIZE;
		item.base=d->physical_start.uintn;
		item.flags.num=MEM_FLAG_RWX;
		convert_attr(d->attribute,&item.flags.bits);
		tag="uefi-mem";
		if(!convert_type(d->type,&item.type,&tag)){
			if(!stopped) item.type=MEM_RESERVED;
			else continue;
		}
		strncpy(item.name,tag,sizeof(item.name)-1);
		{
			bool fatal;
			if(mm_test_phy_mem_validation(&item,false,&fatal))return false;
		}
		if(efi_memory_keep_dma(d->type,stopped)){
			if(!capacity_dma_reservation(entries,&count,&item))return false;
		}else if(mm_phy_map_try_insert(entries,&count,MEM_MAP_MAX,
			&item,false)!=0)return false;
	}
	if(!mm_phy_map_capacity_begin(entries,count))return false;
	mm_phy_init_post_uefi();
	if(!mm_phy_map_capacity_mem_init())return mm_phy_map_capacity_end(&count);
	return mm_phy_map_capacity_end(&count);
}

void mm_scan_memory_uefi(void){
	char*tag;
	efi_memory_descriptor*d;
	memory_map map;
	uint32_t stopped=0;
	const memory_map*extra=NULL;
	size_t extra_count=0;
	int chosen=fdt_address?fdt_path_offset(fdt_address,"/chosen"):-1;
	if(chosen>=0)(void)fdt_getprop_u32(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",0,&stopped);
	bool expected=efi_rt.map_expected||(chosen>=0&&
		fdt_getprop(fdt_address,chosen,"auxiliaryos,pci-dma-stopped",NULL));
	bool pending = expected && stopped != 1;
	if(pending){
		mm_phy_map_require_complete();
		PANIC_IF(!efi_rt.map_valid||!efi_rt.map.map,
			"PCI DMA not stopped: EFI memory map unavailable; refusing DT memory fallback");
	}
	if(unlikely(!efi_rt.map.map))return;
	(void)efi_runtime_get_capacity_extra(&extra,&extra_count);
	if(!mm_uefi_map_capacity(&efi_rt.map,stopped==1,extra,extra_count)){
		if(pending){
			efi_runtime_clear_handoff(true);
			panic("EFI memory map exceeds physical ranges while DMA is active");
		}
		for(int i=0;;i++){
			uint64_t base,size;
			if(!fdt_get_memory(fdt_address,i,&base,&size))break;
			if(size){
				efi_runtime_clear_handoff(true);
				return;
			}
		}
		efi_runtime_clear_handoff(true);
		panic("EFI memory map exceeds %u physical ranges; no alternate RAM source",
			MEM_MAP_MAX);
	}
	for(size_t i=0;i<extra_count;i++){
		int r=add_phy_range(&((memory_map*)extra)[i]);
		if(!r)continue;
		if(pending){
			efi_runtime_clear_handoff(true);
			panic("PCI DMA not stopped: cannot reserve EFI table (%d)",r);
		}
		bool has_ram=false;
		for(int j=0;;j++){
			uint64_t base,size;
			if(!fdt_get_memory(fdt_address,j,&base,&size))break;
			if(size){has_ram=true;break;}
		}
		if(!has_ram){
			efi_runtime_clear_handoff(true);
			panic("EFI memory map exceeds %u physical ranges; no alternate RAM source",
				MEM_MAP_MAX);
		}
		efi_runtime_clear_handoff(true);
		return;
	}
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
		strncpy(map.name,tag,sizeof(map.name)-1);
		int r=efi_memory_keep_dma(d->type,stopped==1)?
			add_dma_reservation(&map):add_phy_range(&map);
		if(unlikely(r))log_warn("cannot register UEFI reservation at 0x%"FMT_H64": %s",
			map.base,strerror(r));
		PANIC_IF(pending&&r,"PCI DMA not stopped: cannot import EFI memory reservation (%d)",r);
	}
	if(pending)mm_phy_map_sort();
}

bool mm_uefi_map_pending(void){
	return !efi_rt.map_valid&&efi_rt.map_expected;
}

const efi_boot_mem_map*mm_uefi_live_map(void){
	return efi_rt.map_valid&&efi_rt.map.map&&efi_rt.map.desc_size?&efi_rt.map:NULL;
}

bool mm_uefi_ram_overlap(uint64_t base,uint64_t size,
	uint64_t start,uint64_t length){
	return mm_uefi_map_ram_overlap(mm_uefi_live_map(),base,size,start,length);
}

bool mm_uefi_map_ram_overlap(const efi_boot_mem_map*map,uint64_t base,uint64_t size,
	uint64_t start,uint64_t length){
	efi_memory_descriptor*d;
	uint64_t end,limit;
	if(!map||!size||!length||base>UINT64_MAX-size||start>UINT64_MAX-length)return false;
	end=base+size,limit=start+length;
	FOREACH_MAP(d,map){
		uint64_t ram_base,ram_size,ram_end,low,high;
		if(!d->pages||d->pages>UINT64_MAX/PAGE_SIZE)continue;
		if(!efi_memory_is_ram(d->type))continue;
		ram_base=d->physical_start.uintn;
		ram_size=d->pages*PAGE_SIZE;
		if(!ram_size||ram_base>UINT64_MAX-ram_size)continue;
		ram_end=ram_base+ram_size;
		low=base>ram_base?base:ram_base;
		high=end<ram_end?end:ram_end;
		if(low<high&&low<limit&&start<high)return true;
	}
	return false;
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
