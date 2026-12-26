/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-boot-memory"
#include"boot-memory-private.h"
#include<libfdt.h>
#include<platform.h>
#include<efi/efi_spec.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/boot-memory.h>
#include<kernel/mm/unusable.h>
#include<kernel/firmware/efi-rt.h>

#define BOOT_COOKIE_OFFSET 0x2a000U
#define BOOT_COOKIE_SIZE   0x68U
#define BOOT_COOKIE_MAGIC  0xc1f8db40U
#define INFO_BLOCK_MAGIC   0x6b6c4249U
#define BOOT_TREE_MAX      0x100000U

typedef struct boot_mapping{
	void*pointer;
	void*alias;
}boot_mapping;

static qcom_boot_region boot_regions[QCOM_BOOT_MAX_REGIONS];

static void boot_unmap(boot_mapping*map){
	if(map->alias)vfree(map->alias);
	memzero(map,sizeof(*map));
}

static int boot_map(boot_mapping*map,uint64_t base,uint64_t size,bool mmio){
	uintn_t address;
	if(!size||base>UINTN_MAX||size>SIZE_MAX||base>PHY_ADDR_MAX||size>PHY_ADDR_MAX-base)return ERANGE;
	address=mm_map_kernel_phy_mem(base,size,mmio?MEM_MMIO:MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE|(mmio?MEM_FLAG_UNCACHED:0)});
	if(!address)return errno?:ENOMEM;
	map->pointer=(void*)address;
	if(address>=VIRT_VMALLOC_START&&address<VIRT_VMALLOC_END)
		map->alias=(void*)(uintn_t)round_down(address,PAGE_SIZE);
	return 0;
}

static bool boot_dram_range(uint64_t base,uint64_t size){
	if(!size||size>UINT64_MAX-base)return false;
	/* never read a page the old system kept */
	if(base>UINTN_MAX||size>UINTN_MAX-base||mm_range_has_unusable(round_down(base,PAGE_SIZE),
		round_up(base+size,PAGE_SIZE)-round_down(base,PAGE_SIZE)))return false;
	uint64_t end=base+size;
	for(uint64_t at=base;at<end;){
		uint64_t next=at,low,length;
		for(int i=0;fdt_get_memory(fdt_address,i,&low,&length);i++)
			if(length&&low<=at&&length<=UINT64_MAX-low&&low+length>next)next=low+length;
		if(next==at)return false;
		at=next;
	}
	return true;
}

static int boot_map_dram(boot_mapping*map,uint64_t base,uint64_t size){
	if(!boot_dram_range(base,size))return EACCES;
	int error=boot_map(map,base,size,false);
	return error==ENOENT?EINVAL:error;
}

static int boot_tree(boot_mapping*map){
	boot_mapping cookie={0};
	uint64_t base,size,address,length;
	int node,error;
	node=fdt_node_offset_by_compatible(fdt_address,-1,"qcom,sm8550-imem");
	if(node<0)node=fdt_node_offset_by_compatible(fdt_address,-1,"qcom,msm-imem");
	if(node<0||!fdt_get_reg(fdt_address,node,0,&base,&size)||size<BOOT_COOKIE_OFFSET+BOOT_COOKIE_SIZE)return ENOENT;
	if(base>UINT64_MAX-BOOT_COOKIE_OFFSET)return ERANGE;
	if((error=boot_map(&cookie,base+BOOT_COOKIE_OFFSET,BOOT_COOKIE_SIZE,true)))return error;
	uint8_t*p=cookie.pointer;
	if(mmio_read32(p)!=BOOT_COOKIE_MAGIC||mmio_read32(p+4)!=3){boot_unmap(&cookie);return ENOENT;}
	address=mmio_read32(p+0x58)|((uint64_t)mmio_read32(p+0x5c)<<32);
	length=mmio_read32(p+0x60)|((uint64_t)mmio_read32(p+0x64)<<32);
	boot_unmap(&cookie);
	if(length<sizeof(struct fdt_header)||length>BOOT_TREE_MAX)return EINVAL;
	if((error=boot_map_dram(map,address,length)))return error;
	if(fdt_check_full(map->pointer,length)){boot_unmap(map);return EINVAL;}
	return 0;
}

static int boot_region_table(size_t*count){
	boot_mapping tree={0},info={0},table={0};
	uint64_t base,length,address,entries;
	int node,size,error;
	if((error=boot_tree(&tree)))return error;
	node=fdt_path_offset(tree.pointer,"/sw/uefi/uefiplat");
	const void*payload=node<0?NULL:fdt_getprop(tree.pointer,node,"payload",&size);
	error=payload&&size>0?qcom_boot_config_info(payload,size,&base,&length):ENOENT;
	boot_unmap(&tree);
	if(error)return error==ENOENT?EINVAL:error;
	if((error=boot_map_dram(&info,base,0x58)))return error;
	const uint8_t*p=info.pointer;
	uint32_t magic=qcom_boot_le32(p),version=qcom_boot_le32(p+4);
	address=qcom_boot_le64(p+0x48),entries=qcom_boot_le64(p+0x50);
	boot_unmap(&info);
	if(magic!=INFO_BLOCK_MAGIC||version<0x10002||version>0x10010)return EINVAL;
	if(!entries||entries>QCOM_BOOT_MAX_REGIONS)return ERANGE;
	length=entries*sizeof(*boot_regions);
	if((error=boot_map_dram(&table,address,length)))return error;
	memcpy(boot_regions,table.pointer,length);
	boot_unmap(&table);
	if((error=qcom_boot_regions_validate(boot_regions,length,entries)))return error;
	*count=entries;
	return 0;
}

static int boot_add_ram(size_t count,uint64_t*total){
	uint64_t low,length;
	int error;
	*total=0;
	for(size_t i=0;i<count;i++){
		const qcom_boot_region*region=&boot_regions[i];
		uint64_t base=qcom_boot_le64(region->base),size=qcom_boot_le64(region->size);
		if(!qcom_boot_region_ram(region)||!size)continue;
		for(int j=0;fdt_get_memory(fdt_address,j,&low,&length);j++){
			if(!length)continue;
			if(low>PHY_ADDR_MAX||length>PHY_ADDR_MAX-low)return ERANGE;
			uint64_t start=round_up(MAX(base,low),PAGE_SIZE);
			uint64_t end=round_down(MIN(base+size,low+length),PAGE_SIZE);
			if(start>=end)continue;
			error=mm_add_phy_mem_simple("qcom-firmware",MEM_AVAILABLE,start,end-start,MEM_FLAG_RWX);
			if(error)return error;
			*total+=end-start;
		}
	}
	return *total>=MIN_MEMORY?0:ENOMEM;
}

static int boot_add_initrd(size_t count){
	void*address;
	size_t size;
	if(!fdt_get_initrd(fdt_address,&address,&size))return 0;
	uintn_t base=(uintn_t)address;
	if(mm_fdt_check_initrd_range(fdt_address,base,size))return 0;
	/* ABL loads the live initrd in the firmware's HLOS image reservation. */
	if(!qcom_boot_loader_range(boot_regions,count,base,size))return 0;
	return mm_add_phy_mem_simple("loader-initrd",MEM_AVAILABLE,base,size,MEM_FLAG_READABLE);
}

static int qcom_boot_memory_scan(void){
	size_t count;
	uint64_t total;
	int error;
	if(efi_rt.map.map||!qcom_boot_native_handoff(fdt_address))return ENOENT;
	if((error=boot_region_table(&count)))return error;
	/* Limit boot-only metadata to the firmware's native image handoff. */
	uint64_t image=(uintptr_t)image_phy_start;
	size_t size=(uintn_t)&kernel_end-(uintn_t)&kernel_start;
	if((error=qcom_boot_image_validate(boot_regions,count,image,size)))return error;
	if((error=boot_add_ram(count,&total)))return error;
	if((error=boot_add_initrd(count)))return error;
	log_info("using %zu firmware regions to admit 0x%"FMT_H64" bytes of RAM",count,total);
	return 0;
}

static const mm_boot_memory_source qcom_boot_memory={
	.name="Qualcomm firmware",
	.scan=qcom_boot_memory_scan,
};
REGISTER_MM_BOOT_MEMORY_SOURCE(qcom_boot_memory);
