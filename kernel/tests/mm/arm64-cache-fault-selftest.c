/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Cache maintenance reports WnR=1 like a store, and CM=1, which a store does not. */
#define TAG "arm64-cache-fault"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<reference/esr.h>
#include<context.h>
#include<mmu.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/task/context.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

#define TEST_BASE UINT64_C(0x10000000)

static unsigned passed,failed;

static void check(bool good,const char*name){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",name);}
}

static uint64_t frame_at(mm_struct*mm){
	table_desc*leaf=mmu_lookup_map_in(mm->root,TEST_BASE,NULL);
	return leaf&&leaf->valid?ADDR_FROM_PAGE(leaf->page):0;
}

static void attach(task*current,mm_struct*mm){
	uintn_t flags=irq_save();
	current->mm=mm;
	if(mm)mm_activate(mm);
	else mm_deactivate();
	irq_restore(flags);
}

// what an access from user mode gets that reports a write, by a store or by cache maintenance
static bool user_fault(mm_struct*mm,esr_iss_fsc fsc,bool maintenance){
	static cpu_context ctx;
	task*current=task_current();
	mm_struct*saved=current->mm;
	ctx=(cpu_context){.arch=ARCH_ARM64,.size=CPU_CONTEXT_FRAME_SIZE};
	ctx.arm64.far=TEST_BASE;
	ctx.arm64.esr_data.ISS.data_abrt.DFSC=fsc;
	ctx.arm64.esr_data.ISS.data_abrt.WnR=true;
	ctx.arm64.esr_data.ISS.data_abrt.CM=maintenance;
	ctx.arm64.esr_data.EC=ESR_EC_LOW_EL_DATA_ABRT;
	attach(current,mm_ref(mm));
	bool handled=mm_handle_fault(&ctx);
	attach(current,saved);
	mm_unref(mm);
	return handled;
}

static int cache_fault_selftest(void){
	const uint32_t value=0x5aa55aa5;
	mm_struct*mm=mm_new(),*child=NULL;
	passed=failed=0;
	if(!mm||mm_map_area(mm,TEST_BASE,PAGE_SIZE,VM_READ,VM_PRIVATE|VM_ANON,NULL,0)){
		check(false,"map a page that can only be read");
		goto out;
	}
	check(!user_fault(mm,ESR_ISS_FSC_TRANSLATE_L3,false)&&!frame_at(mm),"a store to a page that can only be read is refused");
	check(user_fault(mm,ESR_ISS_FSC_TRANSLATE_L3,true),"cache maintenance of it brings the page in");
	uint64_t frame=frame_at(mm);
	check(frame&&user_fault(mm,ESR_ISS_FSC_TRANSLATE_L3,true)&&frame_at(mm)==frame,"and leaves one that is there as it is");
	check(!user_fault(mm,ESR_ISS_FSC_PERMISSION_L3,false)&&frame_at(mm)==frame,"where a store is still refused");
	if(mm_protect_area(mm,TEST_BASE,PAGE_SIZE,VM_READ|VM_WRITE)||
		mm_write_user(mm,TEST_BASE,&value,sizeof(value))||!(child=mm_clone(mm))){
		check(false,"share a written page with a clone");
		goto out;
	}
	frame=frame_at(mm);
	check(frame&&frame_at(child)==frame,"a clone has the page of its parent");
	(void)user_fault(child,ESR_ISS_FSC_PERMISSION_L3,true);
	check(frame_at(child)==frame,"cache maintenance does not copy it");
	check(user_fault(child,ESR_ISS_FSC_PERMISSION_L3,false),"a store to it is served");
	check(frame_at(child)&&frame_at(child)!=frame&&frame_at(mm)==frame,"by a copy for the clone alone");
out:
	if(child)mm_unref(child);
	if(mm)mm_unref(mm);
	log_info("ARM64 cache maintenance fault self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(arm64_cache_fault,"arm64-cache-fault","ARM64 faults of cache maintenance",cache_fault_selftest,SELFTEST_DEFAULT);
