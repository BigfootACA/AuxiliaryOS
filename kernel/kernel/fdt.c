/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel fdt base functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<libfdt.h>
#include<stdint.h>
#include<readable.h>
#include<kernel/core/boot.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>

void kernel_fdt_import_cmdline(fdt tree){
	int chosen,len;
	if(!tree||cmdline_get_length())return;
	chosen=fdt_path_offset(tree,"/chosen");
	if(chosen<0)return;
	for(int i=0;i<fdt_stringlist_count(tree,chosen,"bootargs");i++){
		const char*str=fdt_stringlist_get(tree,chosen,"bootargs",i,&len);
		if(str)cmdline_append(str,len);
	}
}

void kernel_check_fdt(void){
	char buff[32];
	const char*str;
	int ret,len;
	if(!fdt_virt_address&&fdt_phy_address){
		uintn_t phys=(uintn_t)fdt_phy_address;
		uintn_t base=round_down(phys,PAGE_SIZE);
		size_t offset=phys-base;
		size_t map_size=round_up(offset+SIZE_2MB,PAGE_SIZE);
		uintn_t addr=mm_map_kernel_phy_block(
			base,map_size,MEM_KERNEL,
			(memory_map_flags){.num=MEM_FLAG_READABLE}
		);
		PANIC_IF(addr==0,"Remap fdt memory failed: %s",strerr);
		fdt_virt_address=(void*)(addr+offset);
	}
	PANIC_IF(!fdt_virt_address,"No valid device tree found");
	ret=fdt_check_header(fdt_virt_address);
	PANIC_IF(ret!=0,"Invalid device tree: %s",fdt_strerror(ret));
	size_t size=fdt_totalsize(fdt_virt_address);
	PANIC_IF((size<=0||size>0x200000),"Invalid device tree size %zu bytes",size);
	log_debug(
		"Device Tree: 0x%"FMT_HS" size %s (0x%"FMT_HS" / %"FMT_S" bytes)",
		(size_t)fdt_phy_address,readable_float(buff,size),size,size
	);
	ret=fdt_path_offset(fdt_virt_address,"/");
	PANIC_IF(ret<0,"No root node found: %s",fdt_strerror(ret));
	if((str=fdt_stringlist_get(fdt_virt_address,ret,"model",0,&len)))
		log_info("Machine model: %*s",len,str);
	kernel_fdt_import_cmdline(fdt_virt_address);
}
