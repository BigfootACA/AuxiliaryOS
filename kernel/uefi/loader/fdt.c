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
#include<kernel/cmdline.h>
#include<efi/guids/file_info.h>

extern const efi_guid gFdtTableGuid;
#define FDT_SIZE SIZE_2MB

static fdt create_fdt(void){
	int r;
	fdt fdt;
	if(unlikely(!(fdt=memalign(FDT_SIZE,FDT_SIZE)))){
		log_warn("failed to allocate fdt");
		return NULL;
	}
	if(unlikely((r=fdt_create_empty_tree(fdt,FDT_SIZE))<0)){
		log_warn("create fdt failed: %s",fdt_strerror(r));
		free(fdt);
		return NULL;
	}
	r=fdt_path_offset(fdt,"/");
	fdt_setprop_u32(fdt,r,"#address-cells",2);
	fdt_setprop_u32(fdt,r,"#size-cells",2);
	fdt_setprop_string(fdt,r,"model","UEFI Loader");
	return fdt;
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

static fdt fdt_from_cmdline(void){
	int r;
	fdt fdt=NULL;
	char16*fp=NULL;
	bool ret=false;
	efi_status status;
	efi_file_info*info=NULL;
	uintn_t ns=sizeof(efi_file_info),rd=0;
	char buff[1024],path[1024];
	efi_file_protocol*root=NULL,*file=NULL;
	if(!cmdline_get_value(buff,sizeof(buff),"dtb"))return NULL;
	if(unlikely(path_resolve(path,sizeof(path),'\\',buff)<=0))
		EDONE(log_warn("bad dtb path: %s",buff));
	if(unlikely(!(root=uefi_loader_get_root())))
		EDONE(log_warn("no root to loading dtb"));
	if(unlikely(!(fp=astr2ustra(path))))
		EDONE(log_warn("convert path failed"));
	status=root->open(root,&file,fp,EFI_FILE_MODE_READ,0);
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
	if(unlikely(!(fdt=zalloc(info->file_size))))
		EDONE(log_warn("allocate dtb size %"FMT_UN" failed",info->file_size));
	rd=info->file_size;
	status=file->read(file,&rd,fdt);
	if(unlikely(efi_error(status)))
		EDONE(log_warn("read %s failed: %s",path,efi_strerr));
	if(unlikely(rd!=info->file_size))
		EDONE(log_warn("read %s size mismatch",path));
	if(unlikely((r=fdt_check_header(fdt))!=0))
		EDONE(log_warn("bad device tree: %s",fdt_strerror(r)));
	log_info(
		"load dtb from %s size 0x%"FMT_HN" (%s)",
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

static fdt find_fdt(efi_system_table*st){
	fdt fdt=NULL;
	if((fdt=fdt_from_cmdline()))return fdt;
	if((fdt=fdt_from_cfg_table(st)))return fdt;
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
	fdt_pack(fdt);
	return true;
	done:
	return false;
}

bool uefi_loader_proc_fdt(efi_system_table*st){
	int r;
	fdt fdt;
	efi_status s;
	void*into=NULL;
	efi_address mem={.ptr=NULL};
	if((fdt=find_fdt(st))){
		if(unlikely((r=fdt_check_header(fdt))!=0))
			EDONE(log_warn("bad device tree: %s",fdt_strerror(r)));
		if(unlikely(!(into=memalign(FDT_SIZE,FDT_SIZE))))
			EDONE(log_warn("allocate device tree failed"));
		memzero(into,FDT_SIZE);
		if(unlikely((r=fdt_open_into(fdt,into,FDT_SIZE))!=0))
			EDONE(log_warn("open device tree failed: %s",fdt_strerror(r)));
		fdt=into;
	}else if(likely((fdt=create_fdt()))){
		log_info("create empty fdt");
	}else return false;
	s=st->boot_services->alloc_pages(
		allocate_any_pages,efi_loader_data,
		FDT_SIZE/PAGE_SIZE,&mem
	);
	if(efi_error(s)||!mem.ptr)EDONE(log_warn(
		"alloc device tree failed: %s",
		efi_status_to_string(s)
	));
	memcpy(mem.ptr,fdt,FDT_SIZE);
	free(fdt);
	fdt=mem.ptr;
	log_info("Device tree blob: 0x%"FMT_HN,(uintn_t)fdt);
	fdt_phy_address=fdt;
	return true;
	done:
	if(into)free(into);
	return false;
}
