// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "arm64-bbm-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include"../../arch/arm64/cpu/mmu/mmu-private.h"
#include"../../arch/arm64/cpu/mmu/bbm-events.h"

#define TEST_VA   SIZE_1GB
#define TEST_PA   SIZE_4GB
#define TEST_SIZE SIZE_2MB

typedef struct bbm_record{
	bbm_event event;
	uint64_t value;
}bbm_record;

static unsigned passed,failed;
static bbm_record sequence[16];
static unsigned events;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static void record(bbm_event event,uint64_t value){
	if(events>=ARRAY_SIZE(sequence))return;
	sequence[events].event=event;
	sequence[events].value=value;
	events++;
}

static bool sequence_is(const bbm_event*want,unsigned count){
	if(events!=count)return false;
	for(unsigned i=0;i<count;i++)if(sequence[i].event!=want[i])return false;
	return true;
}

static bool sequence_is_bbm(table_desc old,table_desc next){
	static const bbm_event want[]={
		BBM_WRITE_INVALID,BBM_BARRIER,BBM_TLBI,BBM_BARRIER2,
		BBM_WRITE_VALID,BBM_FINISH,
	};
	if(!sequence_is(want,ARRAY_SIZE(want)))return false;
	return sequence[0].value==0&&sequence[4].value==next.value&&
		next.value!=old.value;
}

static void hook(unsigned event,uint64_t value){
	record((bbm_event)event,value);
}

static table_desc*slot(mmu_table*root){
	uint8_t level=0;
	return mmu_lookup_map_in(root,TEST_VA,&level);
}

static table_desc establish(mmu_table*root,uint64_t physical){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	uint8_t level=0;
	memzero(root->entry,PAGE_SIZE);
	check(!mmu_map_virt_to_phy(
		root,TEST_VA,physical,TEST_SIZE,MEM_KERNEL,rw
	),"establish an initial valid block");
	table_desc*desc=mmu_lookup_map_in(root,TEST_VA,&level);
	return desc&&desc->valid?*desc:(table_desc){.value=0};
}

static table_desc descriptor(table_desc template,uint64_t physical){
	table_desc next=template;
	next.valid=true;
	next.type=TABLE_DESC_BLOCK;
	next.page=ADDR_TO_PAGE(physical);
	return next;
}

static int run(void){
	table_desc template={.value=0},old,next;
	mmu_table*root=mmu_alloc_tbl();
	if(!root)return ENOMEM;
	passed=failed=0;
	arm64_mmu_fill_block_flags(&template,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});

	old=establish(root,TEST_PA);
	arm64_mmu_bbm_test_install(slot(root),hook);
	events=0;
	next=descriptor(template,TEST_PA);
	mmu_item_set_block(slot(root),2,TEST_PA,&template,TEST_VA,false);
	check(events==2&&sequence[0].event==BBM_WRITE_VALID&&
		sequence[0].value==next.value&&next.value==old.value&&
		sequence[1].event==BBM_FINISH,
		"an unchanged valid block is written without break-before-make");

	events=0;
	old=*slot(root);
	next=descriptor(template,TEST_PA+TEST_SIZE);
	mmu_item_set_block(slot(root),2,TEST_PA+TEST_SIZE,&template,TEST_VA,false);
	check(sequence_is_bbm(old,next),
		"changing the output address performs invalid, DSB, TLBI, DSB, new descriptor, DSB/ISB");

	events=0;
	old=*slot(root);
	template.block.unwritable=true;
	next=descriptor(template,TEST_PA+TEST_SIZE);
	mmu_item_set_block(slot(root),2,TEST_PA+TEST_SIZE,&template,TEST_VA,false);
	check(sequence_is_bbm(old,next),
		"changing attributes performs the same break-before-make sequence");

	table_desc*parent=slot(root);
	old=*parent;
	events=0;
	int error=mmu_map_virt_to_phy(root,TEST_VA+PAGE_SIZE,TEST_PA+TEST_SIZE+PAGE_SIZE,
		PAGE_SIZE,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
	check(!error&&parent->type==TABLE_DESC_TABLE&&sequence_is_bbm(old,*parent),
		"splitting a block publishes its table through the same BBM sequence");
	old=*parent;
	events=0;
	error=mmu_map_virt_to_phy(root,TEST_VA,TEST_PA+TEST_SIZE,TEST_SIZE,
		MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
	check(!error&&parent->type==TABLE_DESC_BLOCK&&sequence_is_bbm(old,*parent),
		"collapsing a table to a block uses the same BBM sequence");

	uint64_t firmware=TEST_VA+2*TEST_SIZE;
	error=mmu_map_virt_to_phy(root,firmware,TEST_PA,PAGE_SIZE,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_RO});
	uint8_t level=0;
	table_desc*leaf=mmu_lookup_map_in(root,firmware,&level);
	check(!error&&leaf&&level==3,"establish an early firmware RAM mapping before normalization");
	arm64_mmu_bbm_test_install(leaf,hook);
	events=0;
	table_desc heap={0};
	arm64_mmu_fill_block_flags(&heap,MEM_HEAP,(memory_map_flags){.num=MEM_FLAG_RW});
	error=arm64_mmu_map_atomic(root,firmware,TEST_PA,PAGE_SIZE,&heap,true);
	check(!error&&events==2&&sequence[0].event==BBM_WRITE_VALID&&sequence[1].event==BBM_FINISH,
		"firmware RAM can become writable allocator RAM without a cacheability change or invalid window");

	arm64_mmu_bbm_test_install(NULL,NULL);
	mmu_free_tbl_rec(root,MMU_ROOT_LEVEL);
	log_info("ARM64 MMU BBM self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mmu_bbm,"arm64-mmu-bbm",
	"ARM64 MMU break-before-make descriptor replacement",run,SELFTEST_DEFAULT);
