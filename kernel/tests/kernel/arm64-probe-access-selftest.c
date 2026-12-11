/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "arm64-probe-access-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<probe-access.h>

/*
 * A probe that aborts returns 1 instead of faulting the kernel, and keeps the
 * syndrome and the address; one that completes behaves as a plain access.
 * Without the fixup each abort below is fatal.
 */
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int arm64_probe_access_selftest(void){
	memory_map_flags rw={.num=MEM_FLAG_RW},ro={.num=MEM_FLAG_RO};
	volatile uint64_t*page,*alias,*gone;
	uint64_t value=0;
	uintn_t phys;
	passed=failed=0;
	/* A heap page: linearly mapped, so its physical address is known. */
	if(!(page=memalign(PAGE_SIZE,PAGE_SIZE)))return ENOMEM;
	phys=mm_virt_to_phys((uintn_t)page);
	page[0]=UINT64_C(0x1122334455667788);
	check(!arm64_probe_read64(page,&value)&&value==UINT64_C(0x1122334455667788),"a mapped word reads through the probe");
	check(!arm64_probe_write64(page,UINT64_C(0xa5a5))&&page[0]==UINT64_C(0xa5a5),"a writable word is written through the probe");

	alias=vmap_phys(phys,PAGE_SIZE,MEM_RESERVED,ro);
	check(alias!=NULL,"map a read-only alias");
	if(alias){
		arm64_probe_last_far=0;
		check(!arm64_probe_read64(alias,&value)&&value==UINT64_C(0xa5a5),"a read-only alias still reads");
		check(arm64_probe_write64(alias,1)==1&&page[0]==UINT64_C(0xa5a5),"a write to a read-only alias aborts and changes nothing");
		check(arm64_probe_last_far==(uint64_t)(uintptr_t)alias&&((arm64_probe_last_esr>>26)&0x3f)==0x25&&
			(arm64_probe_last_esr&BIT(6)),"the abort keeps its address and a data-abort write syndrome");
		vfree((void*)alias);
	}

	gone=vmap_phys(phys,PAGE_SIZE,MEM_RESERVED,rw);
	check(gone!=NULL,"map a second alias to take away");
	if(gone){
		check(!mm_unmap_virt((uintn_t)gone,PAGE_SIZE),"unmap it");
		value=0x77;
		check(arm64_probe_read64(gone,&value)==1&&value==0x77,"a read of an unmapped address aborts and leaves the result alone");
		check(arm64_probe_last_far==(uint64_t)(uintptr_t)gone&&((arm64_probe_last_esr>>26)&0x3f)==0x25,
			"the read abort keeps its address");
		check(arm64_probe_write64(gone,1)==1,"a write to an unmapped address aborts");
		if(!mm_map_virt_to_phy((uintn_t)gone,phys,PAGE_SIZE,MEM_RESERVED,rw))vfree((void*)gone);
	}
	check(!arm64_probe_read64(page,&value)&&value==UINT64_C(0xa5a5),"probes keep working after aborts");
	free((void*)page);
	log_info("arm64 probe access: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_probe_access,"arm64-probe-access",
	"recoverable arm64 probe reads and writes",arm64_probe_access_selftest,SELFTEST_DEFAULT);
