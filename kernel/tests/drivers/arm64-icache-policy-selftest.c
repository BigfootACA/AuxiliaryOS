/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<platform.h>
#include<mmu.h>
#include"../../arch/arm64/lib/cache-policy.h"

static unsigned passed,failed;

static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}

static int icache_policy_selftest(void){
	passed=failed=0;
	uintn_t pipt=(3UL<<14)|4U|(4UL<<16)|BIT(31);
	uintn_t vipt=(2UL<<14)|3U|(3UL<<16)|BIT(31);
	for(unsigned policy=0;policy<4;policy++)for(unsigned coherent=0;coherent<4;coherent++){
		uintn_t ctr=(pipt&~(3UL<<14))|((uintn_t)policy<<14);
		if(coherent&1)ctr|=CTR_IDC;
		if(coherent&2)ctr|=CTR_DIC;
		uintn_t type=arm64_cache_type_fold(0,ctr);
		check(!!(type&ICACHE_ALIASING)==(policy!=3),"only PIPT avoids the alias flag");
		arm64_icache_op expected=policy!=3?ARM64_ICACHE_ALL:
			coherent&2?ARM64_ICACHE_NONE:ARM64_ICACHE_VA;
		check(arm64_icache_invalidation(type)==expected,"aliases use all-cache invalidation independently of DIC");
		check(!!(type&CTR_IDC)==!!(coherent&1),"IDC controls data cleaning independently of I-cache policy");
	}
	uintn_t large=pipt|CTR_IDC|CTR_DIC,small=vipt;
	uintn_t forward=arm64_cache_type_fold(arm64_cache_type_fold(0,large),small);
	uintn_t reverse=arm64_cache_type_fold(arm64_cache_type_fold(0,small),large);
	check((forward&ICACHE_ALIASING)&&(reverse&ICACHE_ALIASING),"any aliasing CPU forces both boot orders to sync all aliases");
	check(!(forward&(CTR_IDC|CTR_DIC))&&!(reverse&(CTR_IDC|CTR_DIC)),"heterogeneous IDC and DIC require every CPU's support");
	check((forward&CTR_IMINLINE)==3&&(forward&CTR_DMINLINE)==(3UL<<16)&&
		(reverse&CTR_IMINLINE)==3&&(reverse&CTR_DMINLINE)==(3UL<<16),"heterogeneous line sizes select the smallest stride");
	check(arm64_cache_type_fold(forward,large)&ICACHE_ALIASING,"a later PIPT CPU cannot clear the alias flag");
	check((forward&CTR_L1IP)==CTR_L1IP_VIPT&&(reverse&CTR_L1IP)==CTR_L1IP_VIPT,"heterogeneous I-cache policies are reported as VIPT");
	uintn_t granule=pipt|(3UL<<CTR_CWG_SHIFT)|(5UL<<CTR_ERG_SHIFT);
	check(arm64_cache_type_fold(granule,pipt|(4UL<<CTR_CWG_SHIFT))==(pipt|(4UL<<CTR_CWG_SHIFT)),
		"the largest write-back granule is reported, and none once one is unknown");
	uintn_t zva=arm64_cache_type_own(pipt,4),sys=arm64_cache_type_fold(0,zva)|CACHE_PUBLISHED;
	check(!(sys&CACHE_ZVA_OFF)&&(arm64_cache_type_own(pipt,4|DCZID_DZP)&CACHE_ZVA_OFF),"DC ZVA is given where it is not prohibited");
	check((arm64_cache_type_fold(zva,arm64_cache_type_own(pipt,5))&CACHE_ZVA_OFF)&&
		(arm64_cache_type_fold(zva,arm64_cache_type_own(pipt,4|DCZID_DZP))&CACHE_ZVA_OFF),"and to no CPU when they differ in it");
	check(arm64_cache_type_joins(zva,small)&&arm64_cache_type_joins(sys,zva),"any CPU joins before programs run, and one like the others after");
	check(!arm64_cache_type_joins(sys,arm64_cache_type_own(pipt,5)),"but not one that clears blocks of another size");
	check(!arm64_cache_type_joins(sys,arm64_cache_type_own(pipt-1,4))&&!arm64_cache_type_joins(sys,arm64_cache_type_own(vipt,4)),
		"nor one of shorter lines or another I-cache policy");
	sys=arm64_cache_type_own(large,4)|CACHE_PUBLISHED;
	check(!arm64_cache_type_joins(sys,arm64_cache_type_own(large&~CTR_IDC,4))&&
		!arm64_cache_type_joins(sys,arm64_cache_type_own(large&~CTR_DIC,4)),"nor one that has lost IDC or DIC");
	sys=zva|CACHE_PUBLISHED;
	check(arm64_cache_type_joins(sys,arm64_cache_type_own(large+1,4))&&!arm64_cache_type_direct(sys,arm64_cache_type_own(large+1,4))&&
		arm64_cache_type_direct(sys,zva),"a stronger CPU joins, and traps what it would say of itself");
	check(arm64_icache_way_size(2U|(127U<<13)|(3U<<3),false)==8192,"legacy CCSIDR decodes 32KiB four-way cache geometry");
	check(arm64_icache_way_size(2U|(63U<<13),false)==4096,"a page-sized VIPT way remains conservatively aliasing");
	check(arm64_icache_way_size(2ULL|(127ULL<<32)|(1024ULL<<3),true)==8192,"CCIDX sets do not overlap the extended associativity");
	mm_struct*mm=mm_new();
	if(!mm)check(false,"allocate a root for the non-memory PFN probe");
	else{
		memory_map_flags flags={.num=MEM_FLAG_ROX};
		check(!mmu_map_virt_to_phy(mm->root,0x2400000,PHY_ADDR_MAX&~(PAGE_SIZE-1UL),
			PAGE_SIZE,MEM_USER_CODE,flags),"unmapped non-memory PFN publishes without touching a kernel alias");
		mm_unref(mm);
	}
	log_info("ARM64 I-cache policy self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(arm64_icache_policy,"arm64-icache-policy","ARM64 instruction cache aliases",icache_policy_selftest,SELFTEST_DEFAULT);
