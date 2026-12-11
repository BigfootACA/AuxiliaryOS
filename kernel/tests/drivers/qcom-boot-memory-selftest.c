/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-boot-memory-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/soc/qcom/boot-memory/boot-memory-private.h"

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static void put32(uint8_t*bytes,uint32_t value){
	for(unsigned i=0;i<4;i++)bytes[i]=(uint8_t)(value>>(i*8));
}

static void put64(uint8_t*bytes,uint64_t value){
	for(unsigned i=0;i<8;i++)bytes[i]=(uint8_t)(value>>(i*8));
}

static void region_init(qcom_boot_region*region,const char*name,uint64_t base,uint64_t size,uint32_t type){
	memzero(region,sizeof(*region));
	strlcpy(region->name,name,sizeof(region->name));
	put64(region->base,base);put64(region->size,size);put32(region->type,type);
	put32(region->attributes,QCOM_BOOT_READY_MEMORY);
}

static void region_cases(void){
	qcom_boot_region regions[4];
	region_init(&regions[0],"RAM",0x10000000,0x400000,7);
	region_init(&regions[1],"Firmware",0x10400000,0x100000,0);
	region_init(&regions[2],"Kernel",0x20000000,0x100000,0);
	region_init(&regions[3],"Runtime",0x30000000,PAGE_SIZE,6);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))==0,"72-byte firmware region ABI validates");
	check(qcom_boot_region_ram(&regions[0])&&!qcom_boot_region_ram(&regions[1])&&
		!qcom_boot_region_ram(&regions[3]),"only reclaimable system memory becomes RAM");
	check(qcom_boot_loader_range(regions,ARRAY_SIZE(regions),0x20001000,PAGE_SIZE),"live initrd fits the HLOS load area");
	strlcpy(regions[2].name,"Firmware",sizeof(regions[2].name));
	int image_error=qcom_boot_image_validate(regions,ARRAY_SIZE(regions),0x20001000,PAGE_SIZE);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))==0&&
		image_error&&image_error!=ENOENT,"recognized ownership without a containing image reservation fails closed");
	strlcpy(regions[2].name,"Kernel",sizeof(regions[2].name));
	check(!qcom_boot_loader_range(regions,ARRAY_SIZE(regions),0x10400000,PAGE_SIZE)&&
		!qcom_boot_loader_range(regions,ARRAY_SIZE(regions),0x200ff000,PAGE_SIZE*2),"firmware and crossing initrds are not promoted");
	check(qcom_boot_regions_validate(regions,sizeof(regions)-1,ARRAY_SIZE(regions))!=0,"truncated table is rejected");
	check(qcom_boot_regions_validate(regions,sizeof(regions),QCOM_BOOT_MAX_REGIONS+1)!=0,"excessive region count is rejected");
	put64(regions[1].base,0x10001000);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))!=0,"a reserved overlap cannot become RAM");
	put64(regions[1].base,0x10400000);
	put64(regions[0].base,0x10000001);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))!=0,"unaligned RAM is rejected");
	put64(regions[0].base,0x10000000);
	put64(regions[1].base,UINT64_MAX-PAGE_SIZE+1);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))!=0,"physical overflow is rejected");
	put64(regions[1].base,0x10400000);
	put32(regions[0].hob,9);
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))==ENODATA,"NoMap cannot supply ordinary RAM");
	put32(regions[0].hob,0);
	put32(regions[0].type,99);
	check(!qcom_boot_region_ram(&regions[0]),"unknown memory types are not reclaimable");
	put32(regions[0].type,7);
	put32(regions[0].attributes,1);
	check(!qcom_boot_region_ram(&regions[0]),"uninitialized or untested system memory is not admitted");
	put32(regions[0].attributes,QCOM_BOOT_READY_MEMORY);
	memset(regions[1].name,'x',sizeof(regions[1].name));
	check(qcom_boot_regions_validate(regions,sizeof(regions),ARRAY_SIZE(regions))!=0,"unterminated names reject an incompatible layout");
}

static void config_cases(void){
	uint64_t base=0,size=0;
	const char valid[]="[Config]\nVersion=3\n[MemoryMap]\n 0xa7601000, 0x1000, \"Info Blk\", AddMem, SYS_MEM, SYS_MEM_CAP, RtData\n";
	check(qcom_boot_config_info(valid,sizeof(valid)-1,&base,&size)==0&&base==0xa7601000&&size==0x1000,
		"firmware payload locates the versioned information block");
	const char outside[]="[RegisterMap]\n0x1000, 0x1000, \"Info Blk\", AddMem\n";
	check(qcom_boot_config_info(outside,sizeof(outside)-1,&base,&size)==ENOENT,"other configuration sections do not supply an info block");
	const char duplicate[]="[MemoryMap]\n0x1000, 0x1000, \"Info Blk\", AddMem\n0x2000, 0x1000, \"Info Blk\", AddMem\n";
	check(qcom_boot_config_info(duplicate,sizeof(duplicate)-1,&base,&size)!=0,"ambiguous information blocks are rejected");
	const char overflow[]="[MemoryMap]\n0xfffffffffffffff0, 0x1000, \"Info Blk\", AddMem\n";
	check(qcom_boot_config_info(overflow,sizeof(overflow)-1,&base,&size)!=0,"information-block overflow is rejected");
}

static void handoff_cases(void){
	uint64_t tree[64];
	check(!qcom_boot_native_handoff(NULL),"missing handoff is not a native boot");
	check(!fdt_create_empty_tree(tree,sizeof(tree))&&qcom_boot_native_handoff(tree),"ordinary FDT permits native discovery");
	int chosen=fdt_add_subnode(tree,0,"chosen");
	check(chosen>=0&&!fdt_setprop_u64(tree,chosen,"linux,uefi-system-table",0)&&!qcom_boot_native_handoff(tree),
		"EFI marker excludes boot-only metadata even when runtime import fails");
	check(!fdt_delprop(tree,chosen,"linux,uefi-system-table")&&
		!fdt_setprop_u64(tree,chosen,"linux,uefi-mmap-start",0)&&!qcom_boot_native_handoff(tree),
		"partial EFI handoff cannot fall back to native metadata");
	check(!fdt_delprop(tree,chosen,"linux,uefi-mmap-start")&&qcom_boot_native_handoff(tree)&&
		!fdt_setprop_empty(tree,chosen,"auxiliaryos,kexec-handover")&&!qcom_boot_native_handoff(tree),
		"a kexec handover never reads the firmware's boot-time DRAM tables");
}

static int qcom_boot_memory_selftest(void){
	region_cases();config_cases();handoff_cases();
	log_info("Qualcomm boot memory self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_boot_memory,"qcom-boot-memory",
	"firmware RAM admission and native initrd storage",qcom_boot_memory_selftest,SELFTEST_DEFAULT);
