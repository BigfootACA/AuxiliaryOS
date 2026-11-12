/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef UEFI_INITRD_TEST_H
#define UEFI_INITRD_TEST_H
#define _EFISTUB_H
#include<efi/protocols/simple_filesystem.h>
#include<efi/protocols/device_path.h>
#include<efi/protocols/load_file.h>
#include<efi/guids/file_info.h>
#include<kernel/storage/block-partition.h>
#define efi_strerr "mock status"
typedef struct uefi_initrd{void*data;size_t size;uintn_t pages;}uefi_initrd;
extern void*uefi_loader_read_file(efi_system_table*,const char*,size_t*);
extern char*ustr2astrna(const char16*,size_t);
extern char16*astr2ustra(const char*);
#include "../kernel/uefi/loader/image.c"
#undef TAG
#include "../kernel/uefi/loader/load-initrd.c"
#undef TAG

const efi_guid gEfiFileInfoGuid={0},gEfiSimpleFileSystemProtocolGuid={0};
const efi_guid gEfiDevicePathProtocolGuid={0},gEfiLoadedImageProtocolGuid={0};
static uint8_t archive[256];
static uint8_t*loaded_initrd;
static efi_load_file2_protocol initrd_protocol;
static efi_file_protocol initrd_file,initrd_root;
static efi_simple_file_system_protocol initrd_fs;

char*ustr2astrna(const char16*p,size_t n){(void)p;(void)n;return NULL;}
char16*astr2ustra(const char*p){
	size_t n=strlen(p)+1;char16*out=malloc(n*sizeof(*out));assert(out);
	for(size_t i=0;i<n;i++)out[i]=(unsigned char)p[i];
	return out;
}
size_t path_resolve(char*out,size_t n,char sep,const char*path){(void)sep;return strlcpy(out,path,n);}
static efi_status efiapi initrd_allocate(efi_allocate_type how,efi_memory_type type,uintn_t pages,efi_address*out){
	assert(how==allocate_any_pages&&type==efi_loader_data&&pages==1);
	loaded_initrd=aligned_alloc(PAGE_SIZE,PAGE_SIZE);assert(loaded_initrd);out->ptr=loaded_initrd;return EFI_SUCCESS;
}
static efi_status efiapi initrd_free(efi_address address,uintn_t pages){(void)pages;free(address.ptr);return EFI_SUCCESS;}
static efi_status efiapi initrd_locate(const efi_guid*g,efi_device_path_protocol**p,efi_handle*h){
	(void)g;(void)p;*h=(efi_handle)&initrd_protocol;return EFI_SUCCESS;
}
static efi_status efiapi initrd_handle(efi_handle h,const efi_guid*g,void**out){(void)g;*out=h;return EFI_SUCCESS;}
static efi_status efiapi initrd_load(efi_load_file2_protocol*l,efi_device_path_protocol*p,bool policy,uintn_t*n,void*out){
	(void)l;(void)p;assert(!policy);
	if(!out){*n=sizeof(archive);return EFI_BUFFER_TOO_SMALL;}
	assert(*n==sizeof(archive));memcpy(out,archive,sizeof(archive));return EFI_SUCCESS;
}
static efi_status efiapi initrd_open_volume(efi_simple_file_system_protocol*v,efi_file_protocol**out){
	(void)v;*out=&initrd_root;return EFI_SUCCESS;
}
static efi_status efiapi initrd_open(efi_file_protocol*r,efi_file_protocol**out,char16*path,uint64_t mode,uint64_t attr){
	(void)r;(void)path;(void)attr;assert(mode==EFI_FILE_MODE_READ);*out=&initrd_file;return EFI_SUCCESS;
}
static efi_status efiapi initrd_close(efi_file_protocol*f){(void)f;return EFI_SUCCESS;}
static efi_status efiapi initrd_info(efi_file_protocol*f,const efi_guid*g,uintn_t*n,void*out){
	(void)f;(void)g;assert(*n>=sizeof(efi_file_info));((efi_file_info*)out)->file_size=sizeof(archive);return EFI_SUCCESS;
}
static efi_status efiapi initrd_read(efi_file_protocol*f,uintn_t*n,void*out){
	(void)f;assert(*n==sizeof(archive));memcpy(out,archive,sizeof(archive));return EFI_SUCCESS;
}
static void retained_initrd(bool loadfile){
	memzero(archive,sizeof(archive));
	size_t offset=archive_entry(archive,"test","boot-ok\n",8);
	(void)archive_entry(archive+offset,"TRAILER!!!",NULL,0);
	setup(false,1);
	efi_boot_services services={.alloc_pages=initrd_allocate,.free_pages=initrd_free,
		.locate_device_path=initrd_locate,.handle_proto=initrd_handle};
	efi_system_table loader_st={.boot_services=&services};
	initrd_protocol.load_file=initrd_load;
	initrd_fs.open_volume=initrd_open_volume;
	initrd_root.open=initrd_open;initrd_root.close=initrd_close;
	initrd_file.get_info=initrd_info;initrd_file.read=initrd_read;initrd_file.close=initrd_close;
	fs=&initrd_fs;
	uefi_initrd initrd={0};
	if(loadfile)assert(uefi_loader_read_initrd(&loader_st,&initrd)==EFI_SUCCESS);
	else{initrd.data=uefi_loader_read_file(&loader_st,"initrd.cpio",&initrd.size);assert(initrd.data);}
	assert(initrd.data==loaded_initrd&&initrd.size==sizeof(archive));
	descriptors[0].physical_start.ptr=initrd.data;
	int chosen=fdt_path_offset(tree,"/chosen");
	assert(!fdt_setprop_u64(tree,chosen,"linux,initrd-start",(uintptr_t)initrd.data));
	assert(!fdt_setprop_u64(tree,chosen,"linux,initrd-end",(uintptr_t)initrd.data+initrd.size));
	efi_runtime_fill_fdt();mm_scan_memory_uefi();mm_reserve_boot_initrd();
	assert(!mm_check_boot_initrd((uintptr_t)initrd.data,initrd.size));
	assert(mm_check_boot_initrd((uintptr_t)initrd.data,initrd.size+1)==EACCES);
	assert(mm_check_boot_initrd((uintptr_t)initrd.data+1,initrd.size-1)==EACCES);
	memory_map item;assert(mm_lookup_phy_map_item(&item,(uintptr_t)initrd.data));
	assert(item.type==MEM_RESERVED&&!strcmp(item.name,"initramfs"));
	assert(!memcmp(initrd.data,archive,initrd.size));
	initrd_unpack=true;extracted=0;assert(initramfs_load());
	assert(extracted==1&&!memcmp(extracted_data,"boot-ok\n",8));
	/* Consume all allocatable pages; the exact source and its tail stay reserved. */
	uintn_t address;while((address=mm_early_reserve_phys("allocation",PAGE_SIZE,PAGE_SIZE)))
		assert(address!=(uintptr_t)initrd.data);
	assert(mm_lookup_phy_map_item(&item,(uintptr_t)initrd.data)&&item.type==MEM_RESERVED);
	printf("retained initrd: %s passed\n",loadfile?"LoadFile2":"file");
	free(initrd.data);
}
#endif
