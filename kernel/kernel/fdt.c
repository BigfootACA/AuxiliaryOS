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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<stdint.h>
#include<readable.h>
#include<kernel/core/boot.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/boot-info.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/unusable.h>

void kernel_fdt_import_cmdline(fdt tree){
	int chosen,len;
	if(!tree||cmdline_get_length())return;
	chosen=of_path_offset(tree,"/chosen");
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
	void*header=NULL;
	bool remap=!fdt_virt_address&&fdt_phy_address;
	if(remap){
		uintn_t phys=(uintn_t)fdt_phy_address;
		uintn_t base=round_down(phys,PAGE_SIZE);
		size_t offset=phys-base;
		size_t map_size=round_up(offset+sizeof(struct fdt_header),PAGE_SIZE);
		header=vmap_phys(
			base,map_size,MEM_KERNEL,
			(memory_map_flags){.num=MEM_FLAG_READABLE}
		);
		PANIC_IF(!header,"Remap fdt memory failed: %s",strerr);
		fdt_virt_address=(uint8_t*)header+offset;
	}
	PANIC_IF(!fdt_virt_address,"No valid device tree found");
	ret=fdt_check_header(fdt_virt_address);
	PANIC_IF(ret!=0,"Invalid device tree: %s",fdt_strerror(ret));
	size_t size=fdt_totalsize(fdt_virt_address);
	PANIC_IF((size<=0||size>0x200000),"Invalid device tree size %zu bytes",size);
	if(remap){
		uintn_t phys=(uintn_t)fdt_phy_address;
		size_t offset=phys%PAGE_SIZE;
		/* The header probe is too short to walk its reservations. */
		void*body=vmap_phys(round_down(phys,PAGE_SIZE),round_up(offset+size,PAGE_SIZE),
			MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_READABLE});
		PANIC_IF(!body,"Remap fdt body failed: %s",strerr);
		fdt_virt_address=(uint8_t*)body+offset;
		vfree(header);
	}
	log_debug(
		"Device Tree: 0x%"FMT_HS" size %s (0x%"FMT_HS" / %"FMT_S" bytes)",
		(size_t)fdt_phy_address,readable_float(buff,size),size,size
	);
	ret=of_path_offset(fdt_virt_address,"/");
	PANIC_IF(ret<0,"No root node found: %s",fdt_strerror(ret));
	enum boot_dt_origin dt_origin=BOOT_DT_ORIGIN_FIRMWARE;
	uint8_t recorded_origin;
	if(!fdt_getprop_u8(fdt_virt_address,ret,"auxiliaryos,dt-origin",0,&recorded_origin)&&
		recorded_origin<=BOOT_DT_ORIGIN_LOADER)
		dt_origin=recorded_origin;
	if(fdt_getprop(fdt_virt_address,ret,"auxiliaryos,transport-only",NULL))
		dt_origin=BOOT_DT_ORIGIN_LOADER;
	boot_info_set_dt((uintptr_t)fdt_phy_address,size,dt_origin);
	uint64_t acpi_root;
	if(!fdt_getprop_u64(fdt_virt_address,ret,"auxiliaryos,acpi-root",0,&acpi_root)){
		uint8_t revision=2,origin=BOOT_ACPI_ORIGIN_EFI_20;
		(void)fdt_getprop_u8(fdt_virt_address,ret,"auxiliaryos,acpi-revision",0,&revision);
		(void)fdt_getprop_u8(fdt_virt_address,ret,"auxiliaryos,acpi-origin",0,&origin);
		boot_info_set_acpi(acpi_root,revision,origin);
		if(fdt_getprop(fdt_virt_address,ret,"auxiliaryos,transport-only",NULL))
			boot_info.dt_kind=BOOT_DT_TRANSPORT;
	}
	if((str=fdt_stringlist_get(fdt_virt_address,ret,"model",0,&len)))
		if(boot_info.dt_kind!=BOOT_DT_TRANSPORT)
			log_info("Machine model: %*s",len,str);
	int chosen=fdt_path_offset(fdt_virt_address,"/chosen");
	if(chosen>=0){
		const char*profile=fdt_getprop(fdt_virt_address,chosen,
			"auxiliaryos,kiosk-profile",&len);
		if(profile){
			size_t length=len>0?(size_t)len:0;
			enum boot_kiosk_policy policy=BOOT_KIOSK_POLICY_ONLINE_ONLY;
			bool valid=length==sizeof("kiosk")&&
				!memcmp(profile,"kiosk",sizeof("kiosk"));
			if(length==sizeof("online-only")&&
				!memcmp(profile,"online-only",sizeof("online-only")))
				valid=true,policy=BOOT_KIOSK_POLICY_ONLINE_ONLY;
			else if(valid)policy=BOOT_KIOSK_POLICY_KIOSK;
			boot_info_set_kiosk_policy(policy,false);
		}
	}
	kernel_fdt_import_cmdline(fdt_virt_address);
	/* before the firmware source is chosen: that reads ACPI tables out of RAM */
	mm_unusable_init(false);
	PANIC_IF(boot_info_select()!=0,"select firmware source failed");
	boot_info_publish();
}
