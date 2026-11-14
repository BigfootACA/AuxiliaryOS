/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-boot-map-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static efi_boot_mem_map map_init(uint64_t storage[32],size_t stride){
	memzero(storage,32*sizeof(*storage));
	for(size_t i=0;i<2;i++){
		efi_memory_descriptor*d=(void*)((uint8_t*)storage+i*stride);
		d->type=efi_conventional_memory;
		d->physical_start.uintn=0x100000+i*0x100000;
		d->pages=1;
	}
	return (efi_boot_mem_map){.map=(void*)storage,.map_size=2*stride,.desc_size=stride,.desc_ver=1};
}

static int efi_boot_map_selftest(void){
	uint64_t storage[32];
	efi_boot_mem_map map=map_init(storage,sizeof(efi_memory_descriptor)),bad;
	check(efi_boot_mem_map_valid(&map),"boot map layout validates without runtime tables");
	bad=map;bad.map=NULL;
	check(!efi_boot_mem_map_valid(NULL)&&!efi_boot_mem_map_valid(&bad),"missing maps are rejected");
	bad=map;bad.map_size=0;
	check(!efi_boot_mem_map_valid(&bad),"empty maps are rejected");
	bad=map;bad.map_size--;
	check(!efi_boot_mem_map_valid(&bad),"truncated descriptors are rejected");
	bad=map;bad.desc_size=sizeof(efi_memory_descriptor)-1;
	check(!efi_boot_mem_map_valid(&bad),"undersized descriptor prefixes are rejected");
	bad=map;bad.desc_size++;bad.map_size=bad.desc_size*2;
	check(!efi_boot_mem_map_valid(&bad),"unaligned descriptor strides are rejected");
	bad=map;bad.map=(void*)((uint8_t*)storage+1);
	check(!efi_boot_mem_map_valid(&bad),"unaligned descriptor buffers are rejected");
	bad=map;bad.desc_size=0x1000;bad.map_size=0xfffff000;
	check(!efi_boot_mem_map_valid(&bad),"oversized map is rejected before accessing its span");
	bad=map;bad.map_size=4097*bad.desc_size;
	check(!efi_boot_mem_map_valid(&bad),"excessive descriptor count is rejected before reading entries");
	bad=map;bad.desc_ver=2;
	check(!efi_boot_mem_map_valid(&bad),"unsupported descriptor version is rejected");
	efi_memory_descriptor*first=map.map,*second=(void*)((uint8_t*)map.map+map.desc_size);
	efi_memory_descriptor saved=*first;
	first->physical_start.uintn=0;
	check(!efi_boot_mem_map_valid(&map),"physical zero is rejected");*first=saved;
	first->physical_start.uintn++;
	check(!efi_boot_mem_map_valid(&map),"unaligned physical range is rejected");*first=saved;
	first->pages=0;
	check(!efi_boot_mem_map_valid(&map),"empty physical range is rejected");*first=saved;
	first->pages=UINT64_MAX/PAGE_SIZE+1;
	check(!efi_boot_mem_map_valid(&map),"page multiplication overflow is rejected");*first=saved;
	first->physical_start.uintn=round_down(UINTN_MAX,PAGE_SIZE);first->pages=2;
	check(!efi_boot_mem_map_valid(&map),"physical end overflow is rejected");*first=saved;
	first->type=efi_max_memory_type;
	check(!efi_boot_mem_map_valid(&map),"unsupported memory type is rejected");*first=saved;
	second->physical_start=first->physical_start;
	check(!efi_boot_mem_map_valid(&map),"overlapping descriptors are rejected");
	second->physical_start.uintn=first->physical_start.uintn+PAGE_SIZE;
	check(efi_boot_mem_map_valid(&map),"adjacent physical ranges remain supported");
	map=map_init(storage,sizeof(efi_memory_descriptor)+_Alignof(efi_memory_descriptor));
	check(efi_boot_mem_map_valid(&map),"extended aligned descriptor prefixes remain supported");
	log_info("EFI boot memory map self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_boot_map,"efi-boot-map","EFI boot memory map validation",efi_boot_map_selftest,SELFTEST_DEFAULT);
