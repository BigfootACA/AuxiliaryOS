/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Scan physical memory from flatted device-tree blob
 *
 */

#define TAG "mm-fdt"
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>

static void mm_fdt_add_avail_mem(fdt fdt){
	int i,ret;
	uint64_t base,size;
	for(
		i=0,base=0,size=0;
		fdt_get_memory(fdt,i,&base,&size);
		i++,base=0,size=0
	){
		if(unlikely(size<=0))continue;
		ret=mm_add_phy_mem_simple(
			"memory",MEM_AVAILABLE,
			base,size,MEM_FLAG_RWX
		);
		bool e=unlikely(ret!=0);
		log_printf(
			e?LOG_WARNING:LOG_DEBUG,
			LOG_PREFIX"add memory %d "
			"base 0x%"FMT_H64" size 0x%"FMT_H64" "
			"from fdt%s%s",
			i,base,size,
			e?" failed: ":"",
			e?strerror(ret):""
		);
	}
}

static void mm_fdt_add_initrd_mem(fdt fdt){
	void*base=NULL;
	size_t size=0;
	if(!fdt_get_initrd(fdt,&base,&size))return;
	if(unlikely(!base||size<=0))return;
	mm_add_phy_mem_ptr_simple(
		"initramfs",MEM_KERNEL,base,size,
		MEM_FLAG_READABLE
	);
}

static void mm_fdt_add_fdt_reserved(fdt fdt){
	int ret;
	uint64_t addr,size;
	memory_map item;
	for(int i=0;i<fdt_num_mem_rsv(fdt);i++){
		addr=0,size=0;
		if(fdt_get_mem_rsv(fdt,i,&addr,&size)<0)continue;
		if(unlikely(size==0))continue;
		if(
			mm_lookup_phy_map_item(&item,addr)&&
			(item.type==MEM_MMIO||item.type==MEM_KERNEL)&&
			item.base<=addr&&item.base+item.size>=addr+size
		)continue;
		ret=mm_add_phy_mem_simple(
			"fdt-rsv",MEM_RESERVED,addr,size,
			MEM_FLAG_RW
		);
		bool e=unlikely(ret!=0);
		log_printf(
			e?LOG_WARNING:LOG_DEBUG,
			LOG_PREFIX"reserve memory %d "
			"base 0x%"FMT_H64" size 0x%"FMT_H64" "
			"from fdt%s%s",
			i,addr,size,
			e?" failed: ":"",
			e?strerror(ret):""
		);
	}
}

static int mm_fdt_reserve_region(int index,uint64_t addr,uint64_t size){
	memory_map item;
	int ret;
	if(unlikely(size<=0))return EINVAL;
	if(
		mm_lookup_phy_map_item(&item,addr)&&
		(item.type==MEM_MMIO||item.type==MEM_KERNEL)&&
		item.base<=addr&&item.base+item.size>=addr+size
	)return EEXIST;
	ret=mm_add_phy_mem_simple(
		"fdt-rsv-reg",MEM_RESERVED,addr,size,
		MEM_FLAG_RW
	);
	bool e=unlikely(ret!=0);
	log_printf(
		e?LOG_WARNING:LOG_DEBUG,
		LOG_PREFIX"reserve memory region %d "
		"base 0x%"FMT_H64" size 0x%"FMT_H64" "
		"from fdt%s%s",
		index,addr,size,
		e?" failed: ":"",
		e?strerror(ret):""
	);
	return ret;
}

static void mm_fdt_add_reserved_region(fdt fdt){
	int rsv,r,i;
	uint64_t addr,size;
	if((rsv=fdt_path_offset(fdt,"/reserved-memory"))<0)return;
	if((r=fdt_first_subnode(fdt,rsv))>=0)do{
		for(i=0;fdt_get_reserved_reg(fdt,r,i,&addr,&size);i++)
			(void)mm_fdt_reserve_region(i,addr,size);
	}while((r=fdt_next_subnode(fdt,r))>=0);
}

static bool mm_fdt_alloc_range(uint64_t start,uint64_t length,uint64_t size,uint64_t align,uint64_t*base){
	memory_map item;
	uint64_t end,low,high,candidate=0;
	bool found=false;
	if(!base||!length||start>UINT64_MAX-length)return false;
	if(align<PAGE_SIZE)align=PAGE_SIZE;
	size=round_up(size,PAGE_SIZE);
	end=start+length;
	for(size_t i=0;mm_get_phy_map_item(&item,MEM_AVAILABLE,i);i++){
		low=item.base>start?item.base:start;
		high=item.base+item.size<end?item.base+item.size:end;
		low=round_up(low,align);
		if(high<low||high-low<size)continue;
		candidate=round_down(high-size,align);
		if(candidate>=low)found=true;
	}
	if(found)*base=candidate;
	return found;
}

void mm_fdt_alloc_reserved_memory(void){
	int rsv,r;
	if(unlikely(!fdt_address))return;
	if(unlikely(fdt_check_header(fdt_address)!=0))return;
	fdt_clear_reserved_allocs(fdt_address);
	log_debug("scan dynamic reserved memory");
	if((rsv=fdt_path_offset(fdt_address,"/reserved-memory"))<0){
		log_debug("no reserved memory node");
		return;
	}
	if((r=fdt_first_subnode(fdt_address,rsv))>=0)do{
		uint64_t start,length,size,alignment,base;
		if(!fdt_is_enabled(fdt_address,r))continue;
		if(!fdt_get_reserved_alloc(fdt_address,r,0,&start,&length,&size,&alignment))continue;
		log_debug("allocate dynamic reserved memory node %d",r);
		for(int i=0;fdt_get_reserved_alloc(fdt_address,r,i,&start,&length,&size,&alignment);i++){
			if(!mm_fdt_alloc_range(start,length,size,alignment,&base)){
				log_warn("no free range for dynamic reserved memory %d",i);
				continue;
			}
			if(mm_fdt_reserve_region(i,base,size)!=0){
				log_warn("cannot reserve dynamic reserved memory at 0x%"FMT_H64,base);
				continue;
			}
			if(!fdt_set_reserved_alloc(fdt_address,r,base,size))
				log_warn("cannot retain dynamic reserved region %d at 0x%"FMT_H64,r,base);
			else log_info("reserved dynamic memory at 0x%"FMT_H64" size 0x%"FMT_H64,base,size);
			break;
		}
	}while((r=fdt_next_subnode(fdt_address,r))>=0);
}

static void mm_fdt_add_reserved_mem(fdt fdt){
	mm_fdt_add_initrd_mem(fdt);
	mm_fdt_add_fdt_reserved(fdt);
	mm_fdt_add_reserved_region(fdt);
}

void mm_scan_memory_fdt(void){
	if(unlikely(!fdt_address))return;
	if(unlikely(fdt_check_header(fdt_address)!=0))return;
	mm_fdt_add_avail_mem(fdt_address);
	mm_fdt_add_reserved_mem(fdt_address);
}
