// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "arm64-mmu-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include"../../arch/arm64/cpu/mmu/mmu-private.h"

#define TEST_PA      SIZE_4GB
#define TEST_SPAN    (2*SIZE_2MB)
#define TEST_L0_BASE SIZE_512GB
#define TEST_L1_BASE SIZE_1GB
#define TEST_L2_BASE SIZE_2MB

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool leaf_matches(mmu_table*root,uint64_t address,uint64_t physical){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	table_desc expected={.value=0};
	uint8_t level=0;
	table_desc*desc=mmu_lookup_map_in(root,address,&level);
	if(!desc||!desc->valid||!level||level>3)return false;
	uint64_t block=MMU_BLOCK_SIZE(level);
	arm64_mmu_fill_block_flags(&expected,MEM_KERNEL,rw);
	expected.valid=true;
	expected.type=level==3?TABLE_DESC_BLOCK_L3:TABLE_DESC_BLOCK;
	expected.page=ADDR_TO_PAGE(physical-(address&(block-1)));
	return desc->value==expected.value;
}

static bool maps_span(mmu_table*root,uint64_t base){
	for(size_t off=0;off<TEST_SPAN;off+=PAGE_SIZE)
		if(!leaf_matches(root,base+off,TEST_PA+off))return false;
	return true;
}

static bool absent_span(mmu_table*root,uint64_t base){
	for(size_t off=0;off<TEST_SPAN;off+=PAGE_SIZE)
		if(mmu_lookup_map_in(root,base+off,NULL))return false;
	return true;
}

static void boundary(uint64_t boundary_address,const char*name){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	mmu_table*root=mmu_alloc_tbl();
	uint64_t start=boundary_address-SIZE_2MB;
	int error;
	if(!check(root!=NULL,"allocate an isolated mapping root"))return;
	check(start<boundary_address&&start+TEST_SPAN>boundary_address,
		"the mapping interval straddles the actual boundary");
	memzero(root->entry,PAGE_SIZE);
	error=mmu_map_virt_to_phy(
		root,start,TEST_PA,TEST_SPAN,MEM_KERNEL,rw
	);
	check(error==0,name);
	check(maps_span(root,start),"cross-boundary mapping has the correct PA and attributes");
	check(!mmu_unmap_virt(root,start,TEST_SPAN),"unmap the whole cross-boundary span");
	check(absent_span(root,start),"the cross-boundary span is gone after unmap");
	mmu_free_tbl_rec(root,MMU_ROOT_LEVEL);
}

static int run(void){
	passed=failed=0;
	boundary(TEST_L0_BASE,"512 GiB L0 index boundary");
	boundary(TEST_L1_BASE,"1 GiB L1 index boundary");
	boundary(TEST_L2_BASE,"2 MiB L2 index boundary");
	log_info("ARM64 MMU boundary self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mmu_boundary,"arm64-mmu-boundary",
	"ARM64 MMU cross-level mapping boundaries",run,SELFTEST_DEFAULT);
