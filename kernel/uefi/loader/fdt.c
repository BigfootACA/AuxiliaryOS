/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel UEFI Loader process flatted device tree
 *
 */

#define TAG "uefi-fdt"
#include"uefi_loader.h"
#include<path.h>
#include<libfdt.h>
#include<value.h>
#include<kernel/core/cmdline.h>
#include<efi/guids/file_info.h>
#include<crc.h>

extern const efi_guid gFdtTableGuid;
#define FDT_SIZE SIZE_2MB

// fill a buffer that is already the right size with an empty tree
static bool create_fdt(fdt fdt){
	int r;
	if(unlikely((r=fdt_create_empty_tree(fdt,FDT_SIZE))<0)){
		log_warn("create fdt failed: %s",fdt_strerror(r));
		return false;
	}
	r=fdt_path_offset(fdt,"/");
	fdt_setprop_u32(fdt,r,"#address-cells",2);
	fdt_setprop_u32(fdt,r,"#size-cells",2);
	fdt_setprop_string(fdt,r,"model","UEFI Loader");
	return true;
}

static fdt fdt_from_cfg_table(efi_system_table*st){
	int r;
	fdt*fdt;
	if(!(fdt=uefi_get_cfg_table(st,&gFdtTableGuid)))return NULL;
	log_info("found fdt from config tables");
	if(unlikely((r=fdt_check_header(fdt))==0))return fdt;
	log_warn("bad device tree: %s",fdt_strerror(r));
	return NULL;
}

/*
 * Load a device tree from a file on the loader's volume, or any other volume.
 *
 * Firmware is not obliged to publish one: the EDK2 build shipped for QEMU's
 * virt machine describes the hardware with ACPI and installs no FDT
 * configuration table at all, and a device tree driven kernel has to get its
 * tree from somewhere. So an explicit dtb= wins, the firmware's table is next,
 * and failing both a file next to the loader is tried, which is what makes an
 * ESP built by hand boot without anyone having to set load options.
 */
static fdt fdt_from_file(efi_system_table *st, const char *want)
{
	int r;
	fdt fdt=NULL;
	char16*fp=NULL;
	bool ret=false;
	efi_status status;
	efi_file_info*info=NULL;
	size_t file_size=0;
	uintn_t ns=sizeof(efi_file_info),rd=0;
	char buff[1024],path[1024];
	efi_file_protocol*root=NULL,*file=NULL;
	strlcpy(buff,want,sizeof(buff));
	if(unlikely(path_resolve(path,sizeof(path),'\\',buff)<=0))
		EDONE(log_warn("bad dtb path: %s",buff));
	if(unlikely(!(fp=astr2ustra(path))))
		EDONE(log_warn("convert path failed"));
	status = uefi_loader_open_file(st, fp, &root, &file);
	if(unlikely(efi_error(status)))
		EDONE(log_warn("open %s failed: %s",path,efi_strerr));
	status=efi_out_of_resources;
	do{
		if(info)free(info);
		if(unlikely(!(info=zalloc(ns))))break;
		status=file->get_info(file,&gEfiFileInfoGuid,&ns,info);
	}while(status==efi_buffer_too_small&&ns>0);
	if(unlikely(efi_error(status)||!info))
		EDONE(log_warn("get file info of %s failed: %s",path,efi_strerr));
	if(unlikely(info->file_size<=0))
		EDONE(log_warn("empty dtb %s",path));
	if(unlikely(info->file_size>SIZE_MAX))
		EDONE(log_warn("dtb %s is too large: %"FMT_U64" bytes",path,info->file_size));
	file_size=(size_t)info->file_size;
	if(unlikely(!(fdt=zalloc(file_size))))
		EDONE(log_warn("allocate dtb size %"FMT_U64" failed",info->file_size));
	rd=file_size;
	status=file->read(file,&rd,fdt);
	if(unlikely(efi_error(status)))
		EDONE(log_warn("read %s failed: %s",path,efi_strerr));
	if(unlikely(rd!=info->file_size))
		EDONE(log_warn("read %s size mismatch",path));
	if(unlikely((r=fdt_check_header(fdt))!=0))
		EDONE(log_warn("bad device tree: %s",fdt_strerror(r)));
	log_info(
		"load dtb from %s size 0x%"FMT_H64" (%s)",
		path,info->file_size,readable_int(buff,info->file_size)
	);
	ret=true;
	done:
	if(fp)free(fp);
	if(info)free(info);
	if(!ret&&fdt)free(fdt);
	if(file)file->close(file);
	if(root)root->close(root);
	return ret?fdt:NULL;
}

// the file the loader falls back to when nothing else supplied a tree
#define FDT_DEFAULT_PATH "\\dtb.dtb"

static fdt find_fdt(efi_system_table*st){
	fdt fdt=NULL;
	char want[1024];
	// an explicit dtb= on the command line beats anything else
	if(cmdline_get_value(want,sizeof(want),"dtb")){
		fdt = fdt_from_file(st, want);
		if (fdt)
			return fdt;
		// asked for by name and not usable, do not quietly use another
		log_warn("the requested device tree could not be loaded");
		return NULL;
	}
	if((fdt=fdt_from_cfg_table(st)))return fdt;
	fdt = fdt_from_file(st, FDT_DEFAULT_PATH);
	if (fdt)
		return fdt;
	return NULL;
}

bool uefi_loader_prepare_fdt(fdt fdt,efi_system_table*st,efi_boot_mem_map*map){
	int chosen,root,r;
	if(unlikely(!fdt||!st||!map||!map->map))return false;
	if(unlikely((r=fdt_path_offset(fdt,"/"))<0))
		EDONE(log_warn("cannot get root node"));
	else root=r;
	if((r=fdt_subnode_offset(fdt,root,"memory"))>0)
		fdt_del_node(fdt,r);
	for(int i=0;i<fdt_num_mem_rsv(fdt);i++)
		fdt_del_mem_rsv(fdt,i);
	if(
		(r=fdt_subnode_offset(fdt,root,"chosen"))<0&&
		(r=fdt_add_subnode(fdt,root,"chosen"))<0
	)EDONE(log_warn("cannot get chosen node: %s",fdt_strerror(r)));
	else chosen=r;
	// linux compatible properties
	if(unlikely((r=fdt_setprop_u64(fdt,chosen,"linux,uefi-system-table",(uint64_t)(uintptr_t)st))))
		EDONE(log_warn("cannot update system table prop: %s",fdt_strerror(r)));
	if(unlikely((r=fdt_setprop_u64(fdt,chosen,"linux,uefi-mmap-start",(uint64_t)(uintptr_t)map->map))))
		EDONE(log_warn("cannot update memory map start prop: %s",fdt_strerror(r)));
	if(unlikely((r=fdt_setprop_u32(fdt,chosen,"linux,uefi-mmap-size",(uint32_t)map->map_size))))
		EDONE(log_warn("cannot update memory map size prop: %s",fdt_strerror(r)));
	if(unlikely((r=fdt_setprop_u32(fdt,chosen,"linux,uefi-mmap-desc-size",(uint32_t)map->desc_size))))
		EDONE(log_warn("cannot update memory map desc size prop: %s",fdt_strerror(r)));
	if(unlikely((r=fdt_setprop_u32(fdt,chosen,"linux,uefi-mmap-desc-ver",(uint32_t)map->desc_ver))))
		EDONE(log_warn("cannot update memory map desc version prop: %s",fdt_strerror(r)));
	uint32_t checksum=crc32(map->map,map->map_size);
	if(unlikely((r=fdt_setprop_u32(fdt,chosen,"auxiliaryos,uefi-mmap-crc32",checksum))))
		EDONE(log_warn("cannot record memory map integrity: %s",fdt_strerror(r)));
	blk_boot_partition boot;
	if(uefi_loader_boot_partition(&boot)&&
		(r=fdt_setprop(fdt,chosen,BLK_BOOT_PARTITION_PROP,&boot,sizeof(boot))))
		log_warn("cannot record boot partition: %s",fdt_strerror(r));
	fdt_pack(fdt);
	return true;
	done:
	return false;
}

bool uefi_loader_proc_fdt(efi_system_table*st){
	int r;
	fdt fdt;
	efi_status s;
	efi_address mem={.ptr=NULL};
	/*
	 * Take the pages the device tree will finally live in first, and build
	 * it straight into them.
	 *
	 * This used to assemble the tree in a 2 MiB memalign() scratch buffer
	 * and copy it across, but at this point in the boot the only allocator
	 * that exists is the early pool over .setup.heap, which is a hundred
	 * kilobytes. The scratch allocation could never succeed, so every UEFI
	 * boot failed here with "failed to allocate fdt" and returned a load
	 * error to the firmware.
	 *
	 * Firmware memory is the right home for it anyway: the blob has to
	 * outlive exit_boot_services and be handed to the kernel, which is
	 * exactly what efi_loader_data is for.
	 */
	s=st->boot_services->alloc_pages(
		allocate_any_pages,efi_loader_data,
		FDT_SIZE/PAGE_SIZE,&mem
	);
	if(efi_error(s)||!mem.ptr){
		log_warn(
			"alloc device tree failed: %s",
			efi_status_to_string(s)
		);
		return false;
	}
	memzero(mem.ptr,FDT_SIZE);
	if((fdt=find_fdt(st))){
		if(unlikely((r=fdt_check_header(fdt))!=0))
			EDONE(log_warn("bad device tree: %s",fdt_strerror(r)));
		// expand the one we found into the full sized buffer
		if(unlikely((r=fdt_open_into(fdt,mem.ptr,FDT_SIZE))!=0))
			EDONE(log_warn("open device tree failed: %s",fdt_strerror(r)));
	}else{
		if(unlikely(!create_fdt(mem.ptr)))goto done;
		log_info("create empty fdt");
	}
	fdt=mem.ptr;
	log_info("Device tree blob: 0x%"FMT_HN,(uintn_t)fdt);
	fdt_phy_address=fdt;
	return true;
	done:
	st->boot_services->free_pages(mem,FDT_SIZE/PAGE_SIZE);
	return false;
}

// the initramfs the loader falls back to when the command line names none
#define INITRD_DEFAULT_PATH "\\initramfs.cpio"

/*
 * Load the initramfs and record where it landed in the device tree.
 *
 * The kernel finds it through the same linux,initrd-start and
 * linux,initrd-end properties it would get from any other bootloader, so
 * nothing on the kernel side has to know a UEFI boot is different.
 */
efi_status uefi_loader_load_initrd(efi_system_table*st,fdt fdt){
	int chosen,root,r;
	uefi_initrd initrd={0};
	efi_status status;
	uint64_t start,end;
	char want[1024];
	if(unlikely(!st||!fdt))return efi_invalid_parameter;
	status=uefi_loader_read_initrd(st,&initrd);
	if(status==efi_not_found){
		if(!cmdline_get_value(want,sizeof(want),"initrd"))
			strlcpy(want,INITRD_DEFAULT_PATH,sizeof(want));
		initrd.data=uefi_loader_read_file(st,want,&initrd.size);
		if(!initrd.data||!initrd.size)return efi_not_found;
		initrd.pages=round_up(initrd.size,PAGE_SIZE)/PAGE_SIZE;
	}else if(status!=EFI_SUCCESS){
		log_warn("load EFI initrd failed: %s",efi_status_to_string(status));
		return status;
	}
	if(unlikely((r=fdt_path_offset(fdt,"/"))<0))goto fail;
	root=r;
	if(
		(r=fdt_subnode_offset(fdt,root,"chosen"))<0&&
		(r=fdt_add_subnode(fdt,root,"chosen"))<0
	){
		log_warn("cannot get chosen node: %s",fdt_strerror(r));
		goto fail;
	}
	chosen=r;
	start=(uint64_t)(uintptr_t)initrd.data;
	end=start+initrd.size;
	if(unlikely((r=fdt_setprop_u64(fdt,chosen,"linux,initrd-start",start))!=0)){
		log_warn("cannot set initrd start: %s",fdt_strerror(r));
		goto fail;
	}
	if(unlikely((r=fdt_setprop_u64(fdt,chosen,"linux,initrd-end",end))!=0)){
		log_warn("cannot set initrd end: %s",fdt_strerror(r));
		goto fail;
	}
	log_info(
		"initrd at 0x%"FMT_H64" - 0x%"FMT_H64,
		start,end
	);
	return EFI_SUCCESS;
fail:
	st->boot_services->free_pages((efi_address){.ptr=initrd.data},initrd.pages);
	return efi_load_error;
}
