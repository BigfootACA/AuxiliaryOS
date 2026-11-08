/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "boot-fdt-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<boot-fdt.h>
#include<libfdt.h>
#include"../../fs/cpio/cpio-private.h"
#include<stdlib.h>
#include<string.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t address(const void*tree,const char*name){
	int size;
	const void*data=fdt_getprop(tree,fdt_path_offset(tree,"/chosen"),name,&size);
	fdt64_t result=0;
	if(data&&size==sizeof(result))memcpy(&result,data,sizeof(result));
	return fdt64_to_cpu(result);
}

static bool absent(const void*tree,const char*name){
	return !fdt_getprop(tree,fdt_path_offset(tree,"/chosen"),name,NULL);
}

static void initrd_ranges(fdt tree){
	void*ram=mm_mem_alloc_align(PAGE_SIZE,PAGE_SIZE),*efi=malloc(4096);
	memory_map item;
	if(!check(ram&&efi,"allocate live RAM and EFI transport tree"))goto done;
	uint64_t physical=mm_virt_to_phys((uintn_t)ram);
	if(!check(!fdt_create_empty_tree(efi,4096),
		"build EFI transport tree without memory nodes"))goto done;
	check(initramfs_range_ok(tree,physical,PAGE_SIZE),
		"accept initrd RAM from the live physical map");
	check(initramfs_range_ok(efi,physical,PAGE_SIZE),
		"accept EFI initrd RAM without DT memory nodes");
	check(!initramfs_range_ok(efi,UINT64_MAX-15,32),
		"reject wrapping initrd physical ranges");
	check(!initramfs_range_ok(efi,physical,0),
		"reject empty initrd physical ranges");
	if(mm_get_phy_map_item(&item,MEM_MMIO,0)||mm_get_phy_map_item(&item,MEM_RESERVED,0)){
		check(!initramfs_range_ok(efi,item.base,1),
			"reject non-RAM from the live physical map");
		if(item.base)check(!initramfs_range_ok(efi,item.base-1,2),
			"reject initrd ranges crossing into non-RAM");
	}
done:
	mm_mem_free(ram);
	free(efi);
}

static int selftest(void){
	passed=failed=0;
	void*source=calloc(1,4096),*saved=malloc(4096),*copy=NULL,*empty=NULL;
	size_t size=0,empty_size=0;
	if(!check(source&&saved,"allocate distinct source and validation storage"))goto done;
	if(!check(!fdt_create_empty_tree(source,4096),"build a real source DTB"))goto done;
	fdt32_t cells=cpu_to_fdt32(1);
	if(!check(!fdt_setprop(source,0,"#address-cells",&cells,sizeof(cells))&&
		!fdt_setprop(source,0,"#size-cells",&cells,sizeof(cells)),
		"set root memory cell widths"))goto done;
	int memory=fdt_add_subnode(source,0,"memory@90000000");
	fdt32_t memory_reg[]={cpu_to_fdt32(0x90000000),cpu_to_fdt32(0x100000)};
	if(!check(memory>=0&&
		!fdt_setprop_string(source,memory,"device_type","memory")&&
		!fdt_setprop(source,memory,"reg",memory_reg,sizeof(memory_reg)),
		"add an available-memory range for initrd validation"))goto done;
	int chosen=fdt_add_subnode(source,0,"chosen");
	if(!check(chosen>=0,"add the actual chosen node"))goto done;
	int error=fdt_setprop_string(source,chosen,"bootargs","old command line");
	if(!error)error=fdt_setprop_u64(source,chosen,"linux,initrd-start",UINT64_C(0x90000000));
	if(!error)error=fdt_setprop_u64(source,chosen,"linux,initrd-end",UINT64_C(0x90003003));
	if(!error)error=fdt_setprop_u64(source,chosen,"linux,uefi-system-table",UINT64_C(0x88000000));
	if(!error)error=fdt_setprop_u64(source,chosen,"linux,uefi-mmap-start",UINT64_C(0x88001000));
	if(!error)error=fdt_setprop_u64(source,chosen,"kaslr-seed",42);
	if(!error)error=fdt_setprop_string(source,chosen,"rng-seed","old entropy");
	if(!error)error=fdt_setprop_string(source,chosen,"vendor,keep","retained");
	if(!error)error=fdt_add_mem_rsv(source,UINT64_C(0x80000000),0x10000);
	if(!error)error=fdt_add_mem_rsv(source,UINT64_C(0x81000000),4096);
	if(!error)error=fdt_add_mem_rsv(source,UINT64_C(0x90000000),0x4000);
	if(!check(!error,"populate host firmware, entropy and old initrd metadata"))goto done;
	memcpy(saved,source,4096);
	error=boot_fdt_native_copy(source,4096,UINT64_C(0x81000000),BOOT_FDT_INITRD_PLACEHOLDER,12345,"console=ttyAMA0",&copy,&size);
	if(!check(!error&&copy&&copy!=source,"native boot parameters use an independent owned copy"))goto done;
	check(!memcmp(source,saved,4096),"constructing boot parameters never patches the live firmware tree");
	check(size<=BOOT_FDT_MAX_SIZE&&!fdt_check_full(copy,size),"the packed output is a complete bounded DTB");
	check(absent(copy,"linux,uefi-system-table")&&absent(copy,"linux,uefi-mmap-start"),"native Image boot cannot inherit stale EFI pointers");
	check(absent(copy,"kaslr-seed")&&absent(copy,"rng-seed"),"the new kernel cannot reuse the host entropy seed");
	int node=fdt_path_offset(copy,"/chosen");
	const char*arguments=fdt_getprop(copy,node,"bootargs",NULL);
	const char*vendor=fdt_getprop(copy,node,"vendor,keep",NULL);
	check(arguments&&!strcmp(arguments,"console=ttyAMA0")&&vendor&&!strcmp(vendor,"retained"),"replace bootargs while preserving unrelated properties");
	check(address(copy,"linux,initrd-start")==BOOT_FDT_INITRD_PLACEHOLDER&&address(copy,"linux,initrd-end")==12346,"the private initrd extent is exact");
	check(fdt_num_mem_rsv(copy)==2,"old tree and page-rounded initrd reservations are removed without dropping firmware RAM");
	check(!boot_fdt_native_initrd(copy,UINT64_C(0x95000000),12345),"relocate the private initrd after physical placement");
	check(fdt_totalsize(copy)==size&&address(copy,"linux,initrd-start")==UINT64_C(0x95000000),"relocation preserves packed size and installs the real address");
	uint64_t base=0,length=0;
	check(!fdt_get_mem_rsv(copy,1,&base,&length)&&base==UINT64_C(0x95000000)&&length==12345,"the reservation is relocated with its chosen-node pointers");
	check(boot_fdt_native_initrd(copy,UINT64_C(0x96000000),12346)==EINVAL,"a mismatched initrd extent cannot be silently changed");
	check(address(copy,"linux,initrd-start")==UINT64_C(0x95000000),"failed relocation leaves the previous chosen pointers intact");
	initrd_ranges(source);
	error=boot_fdt_native_copy(source,4096,UINT64_C(0x81000000),0,0,NULL,&empty,&empty_size);
	if(check(!error&&empty,"build native parameters without an initrd or command line")){
		check(absent(empty,"linux,initrd-start")&&absent(empty,"linux,initrd-end")&&absent(empty,"bootargs"),"absent inputs remove every stale host boot property");
		check(fdt_num_mem_rsv(empty)==1,"unrelated firmware reservation survives an initrd-free boot");
	}
	void*rejected=NULL;
	size_t rejected_size=0;
	check(boot_fdt_native_copy(source,39,0,0,0,NULL,&rejected,&rejected_size)==EINVAL&&!rejected,"reject a truncated header before parsing");
	check(!memcmp(source,saved,4096),"all successful and failed transforms preserve the source DTB");
done:
	free(empty);
	free(copy);
	free(saved);
	free(source);
	log_info("native boot FDT self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(boot_fdt,"boot-fdt","Native Linux DTB copy, reservations and initrd relocation",selftest,SELFTEST_DEFAULT);
