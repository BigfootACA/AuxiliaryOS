/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "arm64-mmu-failure"
#include<kernel/tests/selftest.h>
#include"../../arch/arm64/cpu/mmu/mmu-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t digest(mmu_table*table,unsigned level){
	uint64_t hash=UINT64_C(14695981039346656037);
	for(unsigned i=0;i<ARRAYLEN(table->entry);i++){
		table_desc desc=table->entry[i];
		hash=(hash^desc.value)*UINT64_C(1099511628211);
		if(desc.valid&&level<3&&desc.type==TABLE_DESC_TABLE)
			hash^=digest((void*)mm_phys_to_virt(ADDR_FROM_PAGE(desc.page)),level+1);
	}
	return hash;
}

static void failures(unsigned scenario,bool publication){
	unsigned rejected=0;
	bool complete=false;
	page*backing=alloc_pages_flags(0,0);
	if(!check(backing!=NULL,"allocate inventory-tracked old backing"))return;
	uint64_t oldpa=page_to_phys(backing);
	uint32_t users=backing->user_mappings,code=backing->user_executable_mappings;
	for(unsigned at=1;at<32;at++){
		mmu_table*root=mmu_alloc_tbl();
		if(!check(root!=NULL,"allocate failure-injection root"))break;
		uint64_t address=SIZE_512GB-SIZE_2MB,physical=SIZE_4GB;
		size_t size=2*SIZE_2MB;
		memory_map_flags rx={.num=MEM_FLAG_ROX};
		int error=0;
		if(scenario==1)error=mmu_map_virt_to_phy(root,address,oldpa,PAGE_SIZE,MEM_USER_CODE,rx);
		if(scenario==2){
			address=SIZE_1GB+PAGE_SIZE,size=PAGE_SIZE;
			error=mmu_map_virt_to_phy(root,SIZE_1GB,SIZE_4GB,SIZE_1GB,MEM_USER_CODE,rx);
		}
		if(!check(!error,"establish the original tree before injection")){
			mmu_free_tbl_rec(root,0);
			break;
		}
		uint64_t before=digest(root,0);
		uint32_t before_users=backing->user_mappings,before_code=backing->user_executable_mappings;
		arm64_mmu_map_fail(root,publication?0:at,publication?at:0);
		error=mmu_map_virt_to_phy(root,address,physical,size,MEM_USER_CODE,rx);
		arm64_mmu_map_fail(NULL,0,0);
		if(error){
			rejected++;
			check(error==(publication?EFAULT:ENOMEM),"injected mapping failure reaches the caller");
			check(digest(root,0)==before,"failure preserves every original descriptor and all holes");
			check(backing->user_mappings==before_users&&backing->user_executable_mappings==before_code,
				"failure preserves overwritten backing inventory");
		}else{
			uint8_t level=0;
			table_desc*first=mmu_lookup_map_in(root,address,&level);
			bool first_ok=first&&ADDR_FROM_PAGE(first->page)+(address&(MMU_BLOCK_SIZE(level)-1))==physical;
			table_desc*last=mmu_lookup_map_in(root,address+size-PAGE_SIZE,&level);
			check(first_ok&&last&&ADDR_FROM_PAGE(last->page)+((address+size-PAGE_SIZE)&(MMU_BLOCK_SIZE(level)-1))==physical+size-PAGE_SIZE,
				"the first non-failing attempt publishes the entire range");
			complete=true;
		}
		mmu_free_tbl_rec(root,0);
		check(backing->user_mappings==users&&backing->user_executable_mappings==code,
			"teardown restores the backing's initial inventory");
		if(complete)break;
	}
	check(complete&&rejected>=2,"inject every allocation/publication, including after a staged L0 entry and at nested splits");
	free_page(backing);
}

static void journal_failure(void){
	mmu_table*root=mmu_alloc_tbl();
	if(!check(root!=NULL,"allocate a root for a many-slot overwrite"))return;
	memory_map_flags rw={.num=MEM_FLAG_RW},rx={.num=MEM_FLAG_ROX};
	size_t size=10*SIZE_2MB;
	if(!check(!mmu_map_virt_to_phy(root,SIZE_1GB,SIZE_4GB,size,MEM_USER,rw),
		"establish ten existing block mappings"))goto done;
	uint64_t before=digest(root,0);
	arm64_mmu_map_fail(root,1,0);
	int error=mmu_map_virt_to_phy(root,SIZE_1GB,SIZE_4GB,size,MEM_USER_CODE,rx);
	arm64_mmu_map_fail(NULL,0,0);
	check(error==ENOMEM,"a larger transaction propagates journal storage exhaustion");
	check(digest(root,0)==before,"journal exhaustion after staged overwrites preserves all ten old mappings");
	check(!mmu_map_virt_to_phy(root,SIZE_1GB,SIZE_4GB,size,MEM_USER_CODE,rx),
		"a larger transaction succeeds after the injected journal failure is removed");
done:
	mmu_free_tbl_rec(root,0);
}

static void page_runs(void){
	enum{PAGES=16};
	page*pages[PAGES];
	unsigned made=0,rejected=0,same=0,counted=0;
	const uint64_t address=SIZE_1GB+SIZE_2MB-PAGES*PAGE_SIZE;
	memory_map_flags rx={.num=MEM_FLAG_ROX};
	mmu_table*root=mmu_alloc_tbl(),*single=mmu_alloc_tbl();
	while(made<PAGES&&(pages[made]=alloc_pages_flags(0,0)))made++;
	if(!check(root&&single&&made==PAGES,"allocate the pages of a run"))goto done;
	uint64_t before=digest(root,0);
	for(unsigned at=1;at<8;at++){
		arm64_mmu_map_fail(root,at,0);
		int error=mmu_map_pages(root,address,pages,PAGES,MEM_USER_CODE,rx);
		arm64_mmu_map_fail(NULL,0,0);
		if(!error)break;
		rejected++;
		check(error==ENOMEM&&digest(root,0)==before&&!pages[0]->user_mappings,
			"a run without a table to go in leaves the tree and the inventory alone");
	}
	check(rejected==3,"every table of a run was missing once");
	for(unsigned i=0;i<PAGES;i++)check(!mmu_map_virt_to_phy(single,address+i*PAGE_SIZE,page_to_phys(pages[i]),
		PAGE_SIZE,MEM_USER_CODE,rx),"map a page of the run alone");
	for(unsigned i=0;i<PAGES;i++){
		table_desc*one=mmu_lookup_map_in(single,address+i*PAGE_SIZE,NULL);
		table_desc*all=mmu_lookup_map_in(root,address+i*PAGE_SIZE,NULL);
		if(one&&all&&one->value==all->value)same++;
		if(pages[i]->user_mappings==2&&pages[i]->user_executable_mappings==2)counted++;
	}
	check(same==PAGES,"a run writes the entries each page would get alone");
	check(counted==PAGES,"and counts each page the same");
	before=digest(root,0);
	check(mmu_map_pages(root,address+PAGE_SIZE,pages,2,MEM_USER_CODE,rx)==EEXIST&&
		mmu_map_pages(root,address-PAGE_SIZE,pages,2,MEM_USER_CODE,rx)==EEXIST,"a run does not replace a page");
	check(mmu_map_pages(root,address-PAGE_SIZE,pages,PAGES+2,MEM_USER_CODE,rx)==ERANGE,"nor go past the end of its table");
	check(digest(root,0)==before,"and changes nothing then");
	mmu_clear_page_leaves_deferred(mmu_lookup_map_in(root,address,NULL),PAGES);
	counted=0;
	for(unsigned i=0;i<PAGES;i++)if(!mmu_lookup_map_in(root,address+i*PAGE_SIZE,NULL)&&pages[i]->user_mappings==1)counted++;
	check(counted==PAGES,"clearing the run counts every page out");
done:
	if(root)mmu_free_tbl_rec(root,0);
	if(single)mmu_free_tbl_rec(single,0);
	while(made)free_page(pages[--made]);
}

/* A page of a process gives way to another only for who says that it lets go of it. */
static void overwrites(void){
	const uint64_t address=SIZE_1GB;
	memory_map_flags rw={.num=MEM_FLAG_RW},none={.num=0},replace={.num=MEM_FLAG_RW|MEM_FLAG_REPLACE};
	mmu_table*root=mmu_alloc_tbl();
	page*first=alloc_pages_flags(0,0),*second=alloc_pages_flags(0,0);
	if(!check(root&&first&&second,"allocate two pages for one address"))goto done;
	check(!mmu_map_virt_to_phy(root,address,page_to_phys(first),PAGE_SIZE,MEM_USER,rw)&&
		!mmu_map_virt_to_phy(root,address,page_to_phys(first),PAGE_SIZE,MEM_USER,none),"take a page away");
	table_desc*leaf=mmu_lookup_map_in(root,address,NULL);
	check(leaf&&mmu_leaf_user(leaf)&&!mmu_leaf_user_exec(leaf),"it is still the user's");
	uint64_t before=digest(root,0);
	arm64_mmu_map_expect_overwrite(root);
	check(mmu_map_virt_to_phy(root,address,page_to_phys(second),PAGE_SIZE,MEM_USER,rw)==EEXIST,"another page does not take its place unasked");
	arm64_mmu_map_expect_overwrite(NULL);
	check(digest(root,0)==before&&first->user_mappings==1&&!second->user_mappings,"and nothing changes then");
	check(!mmu_map_virt_to_phy(root,address,page_to_phys(first),PAGE_SIZE,MEM_USER,rw),"the same page may be given back");
	check(!mmu_map_virt_to_phy(root,address,page_to_phys(second),PAGE_SIZE,MEM_USER,replace)&&
		!first->user_mappings&&second->user_mappings==1,"and replaced by who asks for it");
done:
	if(root)mmu_free_tbl_rec(root,0);
	if(first)free_page(first);
	if(second)free_page(second);
}

static int run(void){
	passed=failed=0;
	table_desc original={.value=UINT64_C(0x40000701)},slot=original;
	check(mmu_item_set_next_tbl(&slot,2,(void*)(UINTN_MAX-PAGE_SIZE+1),0,false)==EFAULT,
		"an unresolved child address cannot report publication success");
	check(slot.value==original.value,"failed publication leaves its old descriptor intact");
	for(unsigned scenario=0;scenario<3;scenario++){
		failures(scenario,false);
		failures(scenario,true);
	}
	journal_failure();
	page_runs();
	overwrites();
	log_info("ARM64 MMU failure self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_mmu_failure,"arm64-mmu-failure",
	"ARM64 staged mapping allocation and publication failures",run,SELFTEST_DEFAULT);
