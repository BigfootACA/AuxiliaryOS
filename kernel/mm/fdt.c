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

static void mm_fdt_add_reserved_region(fdt fdt){
	int rsv,r,i,ret;
	uint64_t addr,size;
	memory_map item;
	if((rsv=fdt_path_offset(fdt,"/reserved-memory"))<0)return;
	if((r=fdt_first_subnode(fdt,rsv))>=0)do{
		for(i=0;fdt_get_reg_with_parent(fdt,r,rsv,i,&addr,&size);i++){
			if(unlikely(size<=0))continue;
			if(
				mm_lookup_phy_map_item(&item,addr)&&
				(item.type==MEM_MMIO||item.type==MEM_KERNEL)&&
				item.base<=addr&&item.base+item.size>=addr+size
			)continue;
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
				i,addr,size,
				e?" failed: ":"",
				e?strerror(ret):""
			);
		}
	}while((r=fdt_next_subnode(fdt,r))>=0);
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
