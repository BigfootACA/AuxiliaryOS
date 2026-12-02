// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "riscv-sv32-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<mmu.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../mm/vma/vma-private.h"

#define TEST_VA SIZE_256MB
#define TEST_PA (8ULL*SIZE_1MB)
#define BLOCK SIZE_4MB

static unsigned int failures;

static void check(bool ok,const char*what){
	if(ok)log_debug("PASS: %s",what);
	else failures++,log_error("FAIL: %s",what);
}

static void test_missing_walk_spans(mmu_table*root,memory_map_flags rw){
	uintn_t va=TEST_VA+BLOCK+PAGE_SIZE;
	uintn_t end=TEST_VA+BLOCK*3;
	uint8_t level=0;
	table_desc*d=mmu_lookup_map_in(root,va,&level);
	check(!d&&level==MMU_ROOT_LEVEL+1,
		"report an absent Sv32 root entry at level one");
	check(mm_walk_next(va,d,level,end)==TEST_VA+BLOCK*2,
		"skip only the missing 4 MiB root span");
	check(mmu_map_virt_to_phy(root,TEST_VA+BLOCK*2,TEST_PA+PAGE_SIZE,
		PAGE_SIZE,MEM_KERNEL,rw)==0,
		"map one page below an Sv32 root entry");
	va=TEST_VA+BLOCK*2+PAGE_SIZE;
	d=mmu_lookup_map_in(root,va,&level);
	check(!d&&level==MMU_LAST_LEVEL,
		"report an absent Sv32 child entry at the leaf level");
	check(mm_walk_next(va,d,level,end)==va+PAGE_SIZE,
		"advance one page past a missing Sv32 child entry");
}

static int run(void){
	memory_map_flags rw={.num=MEM_FLAG_RW};
	mmu_table*root=mmu_alloc_tbl();
	table_desc*d;
	uint8_t level=0;

	if(!root)return ENOMEM;
	memzero(root->entry,PAGE_SIZE);
	log_debug("=== RISC-V Sv32 mapping self test start ===");
	check(mmu_map_virt_to_phy(root,TEST_VA,TEST_PA,BLOCK,MEM_KERNEL,rw)==0,
		"map a 4 MiB kernel leaf");
	d=mmu_lookup_map_in(root,TEST_VA,&level);
	check(d&&d->valid&&level==1&&ADDR_FROM_PAGE(d->value>>10)==TEST_PA,
		"4 MiB leaf reports the Sv32 block level and address");
	check(mmu_map_virt_to_phy(root,TEST_VA+BLOCK,
		(uint64_t)RISCV_PHY_ADDR_MAX+1,PAGE_SIZE,MEM_KERNEL,rw)==ERANGE,
		"mapping above the 34-bit Sv32 physical limit fails");
	check(mmu_map_virt_to_phy(root,(uint64_t)UINTN_MAX+1,TEST_PA,
		PAGE_SIZE,MEM_KERNEL,rw)==ERANGE,
		"mapping a virtual address outside the RV32 API fails");
	check(mmu_unmap_virt(root,TEST_VA,BLOCK)==0,
		"unmap the Sv32 leaf");
	test_missing_walk_spans(root,rw);
	mmu_free_tbl_rec(root,MMU_ROOT_LEVEL);
	check(mm_virt_to_phys(0)==UINTN_MAX,
		"the null page stays unmapped after the direct map");
	void*alias=vmap_phys_zero(PAGE_SIZE,MEM_MMIO,rw);
	check(alias&&mm_virt_to_phys((uintn_t)alias)==0,
		"the vmalloc alias still reaches physical page zero");
	if(alias)vfree(alias);
	log_info("=== RISC-V Sv32 mapping self test done: %u failed ===",failures);
	return failures?EIO:0;
}

REGISTER_SELFTEST(riscv_sv32,"riscv-sv32","mm_selftest",
	"RISC-V Sv32 mapping self test",run,SELFTEST_DEFAULT);
