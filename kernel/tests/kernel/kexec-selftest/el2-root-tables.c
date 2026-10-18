/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include"../../../kexec/arm64/handoff-private.h"
#include<stdio.h>

#define ROOT_TEST_TABLE UINT64_C(3)
#define ROOT_TEST_BLOCK UINT64_C(1)
#define ROOT_TEST_PXN (UINT64_C(1)<<53)

static bool check_geometry(unsigned size){
	kexec_test_fixture fixture;
	if(!kexec_fixture_create(&fixture))return false;
	mm_pinned_region*memory=mm_pinned_alloc(1);
	bool success=false;
	if(!memory)goto done;
	unsigned bits=64-size,levels=(bits-12+8)/9,first=4-levels;
	size_t count=UINT64_C(1)<<(bits-12-9*(levels-1)),bytes=count*sizeof(uint64_t);
	size_t offset=PAGE_SIZE-bytes;
	uint64_t base=mm_pinned_phys(memory);
	uint64_t*root=mm_pinned_data(memory)+offset;
	uint64_t*child=mm_pinned_data(memory)+PAGE_SIZE;
	memzero(mm_pinned_data(memory),mm_pinned_size(memory));
	if(offset)((uint64_t*)mm_pinned_data(memory))[0]=ROOT_TEST_BLOCK|ROOT_TEST_PXN;
	root[0]=first?ROOT_TEST_BLOCK:(base+PAGE_SIZE)|ROOT_TEST_TABLE;
	child[0]=ROOT_TEST_BLOCK;
	if(kexec_plan_preserve(fixture.plan,memory,0,PAGE_SIZE,KEXEC_MEMORY_READ))goto done;
	if(!first&&kexec_plan_preserve(fixture.plan,memory,PAGE_SIZE,PAGE_SIZE,KEXEC_MEMORY_READ))goto done;
	kexec_arm64_mmu mmu={
		.apply=true,
		.sctlr=KEXEC_ARM64_SCTLR_MMU_ENABLE,
		.ttbr0=(base+offset)|UINT64_C(1),
		.tcr=size,
	};
	if(kexec_arm64_el2_tables(fixture.plan,&mmu))goto done;
	root[count-1]=first?ROOT_TEST_BLOCK|ROOT_TEST_PXN:(base+PAGE_SIZE)|ROOT_TEST_TABLE|(UINT64_C(1)<<59);
	if(kexec_arm64_el2_tables(fixture.plan,&mmu)!=ENOTSUP)goto done;
	root[count-1]=0;
	/* The address bits below the initial table's alignment are ignored,
	 * unlike its meaningful subpage offset or the separate ASID field. */
	mmu.ttbr0|=(bytes-1)&~UINT64_C(1);
	mmu.ttbr0|=UINT64_C(0x1234)<<48;
	if(kexec_arm64_el2_tables(fixture.plan,&mmu))goto done;
	success=true;
done:
	mm_pinned_unref(memory);
	kexec_fixture_destroy(&fixture);
	return success;
}

static void adjacent_root(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create an exact reduced-root compatibility transaction"))return;
	mm_pinned_region*memory=mm_pinned_alloc(0);
	if(!kexec_check(memory!=NULL,"allocate two adjacent half-page initial tables"))goto done;
	uint64_t*table=mm_pinned_data(memory);
	memzero(table,PAGE_SIZE);
	table[0]=ROOT_TEST_BLOCK;
	table[256]=ROOT_TEST_TABLE|ROOT_TEST_PXN;
	kexec_arm64_mmu mmu={.apply=true,.sctlr=KEXEC_ARM64_SCTLR_MMU_ENABLE,.ttbr0=mm_pinned_phys(memory),.tcr=26};
	if(!kexec_check(
		!kexec_plan_preserve(fixture.plan,memory,0,PAGE_SIZE,KEXEC_MEMORY_READ),
		"retain neighboring tables without conflating their initial-table bounds"
	))goto done;
	kexec_check(!kexec_arm64_el2_tables(fixture.plan,&mmu),"permissions in the next root do not change the selected half-page table");
	table[0]=mmu.ttbr0|ROOT_TEST_TABLE;
	mmu.tcr=35;
	kexec_check(kexec_arm64_el2_tables(fixture.plan,&mmu)==ENOTSUP,"a descendant still checks every entry in its complete table page");
done:
	mm_pinned_unref(memory);
	kexec_fixture_destroy(&fixture);
}

static void missing_descendant(void){
	kexec_test_fixture fixture;
	if(!kexec_check(kexec_fixture_create(&fixture),"create reduced-root ownership rejection resources"))return;
	mm_pinned_region*memory=mm_pinned_alloc(1);
	if(!kexec_check(memory!=NULL,"allocate a reduced root and an unretained descendant"))goto done;
	uint64_t*root=mm_pinned_data(memory)+PAGE_SIZE-128;
	memzero(mm_pinned_data(memory),mm_pinned_size(memory));
	root[0]=(mm_pinned_phys(memory)+PAGE_SIZE)|ROOT_TEST_TABLE;
	kexec_arm64_mmu mmu={
		.apply=true,
		.sctlr=KEXEC_ARM64_SCTLR_MMU_ENABLE,
		.ttbr0=mm_pinned_phys(memory)+PAGE_SIZE-128,
		.tcr=39,
	};
	if(!kexec_check(
		!kexec_plan_preserve(fixture.plan,memory,0,PAGE_SIZE,KEXEC_MEMORY_READ),
		"retain only the page containing the selected reduced root"
	))goto done;
	kexec_check(kexec_arm64_el2_tables(fixture.plan,&mmu)==EFAULT,"reduced root ownership cannot authorize an unretained descendant");
done:
	mm_pinned_unref(memory);
	kexec_fixture_destroy(&fixture);
}

void kexec_test_el2_roots(void){
	for(unsigned size=16;size<=39;size++){
		char description[112];
		snprintf(description,sizeof(description),"T0SZ %u validates its exact retained root, final entry, ASID and ignored alignment bits",size);
		kexec_check(check_geometry(size),description);
	}
	adjacent_root();
	missing_descendant();
}
