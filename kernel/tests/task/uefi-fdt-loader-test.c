/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "uefi-fdt-loader-test"
#include"../../uefi/loader/uefi_loader.h"
#include<libfdt.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int uefi_fdt_loader_test(void){
	uint8_t blob[128]={0};
	uint8_t tree[512] cdecl_attr(aligned(8));
	struct fdt_header*header=(void*)blob;
	header->magic=cpu_to_fdt32(FDT_MAGIC);
	header->totalsize=cpu_to_fdt32(64);
	check(uefi_loader_fdt_file_fits(blob,sizeof(blob)),"totalsize within the file is accepted");
	check(!uefi_loader_fdt_file_fits(blob,40),"a 40-byte file cannot contain a complete header");
	header->totalsize=cpu_to_fdt32(129);
	check(!uefi_loader_fdt_file_fits(blob,sizeof(blob)),"totalsize beyond the file is rejected");
	if(fdt_create_empty_tree(tree,sizeof(tree))||
	   fdt_add_mem_rsv(tree,0x1000,0x1000)||
	   fdt_add_mem_rsv(tree,0x3000,0x1000)||
	   fdt_add_mem_rsv(tree,0x5000,0x1000)||
	   fdt_add_mem_rsv(tree,0x7000,0x1000))
		check(false,"create tree with four memory reservations");
	else{
		uefi_loader_clear_fdt_reservations(tree);
		check(fdt_num_mem_rsv(tree)==0,"UEFI loader clears all memory reservations");
	}
	log_info("UEFI FDT loader self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(uefi_fdt_loader,"uefi-fdt-loader","UEFI loader file-size bounds",uefi_fdt_loader_test,SELFTEST_DEFAULT);
