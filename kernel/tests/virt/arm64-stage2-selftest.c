/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-stage2-test"
#include<arch/arm64/virt-stage2.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>
#include<hyp.h>
#include<errno.h>

#define TEST_IPA UINT64_C(0x10000000)
#define TEST_HOLE UINT64_C(0x20000000)
#define TEST_BOUNDARY (UINT64_C(1)<<30)
#define PAR_ADDRESS_MASK UINT64_C(0x0000fffffffff000)

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool hardware_address(arm64_stage2*stage2,uint64_t address,uint64_t physical,bool write){
	uint64_t par=0;
	return !arm64_stage2_probe(stage2,address,write,&par)&&!(par&1)&&(par&PAR_ADDRESS_MASK)==physical;
}

static bool hardware_fault(arm64_stage2*stage2,uint64_t address,bool write){
	uint64_t par=0;
	return !arm64_stage2_probe(stage2,address,write,&par)&&(par&1);
}

static void rearm_test(arm64_stage2*stage2,uint64_t address,uintn_t expected){
	uint64_t root=arm64_stage2_root(stage2);
	uintn_t physical=0;
	arm64_stage2_revoke(stage2);
	arm64_stage2_revoke(stage2);
	check(arm64_stage2_lookup(stage2,address,VIRT_MEMORY_READ,&physical)==EFAULT,"nested root retirement keeps every mapping inaccessible");
	if(hyp_is_available())check(hardware_fault(stage2,address,false),"retired root faults in the physical EL2 walker");
	check(!arm64_stage2_restore(stage2)&&arm64_stage2_root(stage2)==root,"rearm retains the original physical root and all child tables");
	check(
		!arm64_stage2_lookup(stage2,address,VIRT_MEMORY_READ,&physical)&&physical==expected,
		"rearmed root restores the exact original backing after repeated revocation"
	);
	check(arm64_stage2_lookup(stage2,address,VIRT_MEMORY_WRITE,&physical)==EACCES,"rearm preserves the original read-only permission");
	if(hyp_is_available()){
		check(hardware_address(stage2,address,expected,false),"hardware reaches the same backing through a rearmed root");
		check(hardware_fault(stage2,address,true),"hardware cannot recover old write rights by rearming");
	}
}

static void hardware_tests(arm64_stage2*first,arm64_stage2*second,uintn_t physical){
	if(!hyp_is_available()){
		log_debug("ARM64 Stage-2 hardware probe unavailable on this CPU");
		return;
	}
	check(hardware_address(first,TEST_IPA,physical,false),"actual EL2 walker maps an authorized guest IPA to pinned host RAM");
	check(hardware_fault(first,TEST_IPA,true),"actual EL2 walker faults on a write to read-only guest RAM");
	check(hardware_address(second,TEST_IPA,physical+PAGE_SIZE,true),"a different immutable root changes backing and write rights");
	check(hardware_fault(second,TEST_HOLE,false),"actual EL2 walker rejects a hole");
	check(hardware_fault(second,physical,false),"owning RAM at another IPA does not expose its host physical address");
	check(hardware_fault(second,arm64_stage2_root(second),false),"the guest cannot access its own host-owned Stage-2 root");
	uintn_t kernel=mm_virt_to_phys((uintn_t)hardware_tests);
	check(kernel!=UINTN_MAX&&hardware_fault(second,kernel,false),"host kernel physical memory is absent from Stage-2");
	check(hardware_address(first,TEST_BOUNDARY-PAGE_SIZE,physical,false),"hardware translates the last page in a root branch");
	check(hardware_address(first,TEST_BOUNDARY,physical+PAGE_SIZE,false),"hardware translates the first page across a root branch");
	bool retired=true;
	for(unsigned iteration=0;iteration<16;iteration++){
		if(!hardware_address(second,TEST_IPA,physical+PAGE_SIZE,true)||
			!hardware_address(first,TEST_IPA,physical,false)||!hardware_fault(first,TEST_IPA,true))retired=false;
	}
	check(retired,"alternating roots with the same diagnostic VMID never reuse stale physical mappings or permissions");
	hyp_info before={0},after={0};
	uint64_t sctlr_before,sctlr_after,par_before,par_after,ttbr_before,ttbr_after;
	uintn_t interrupts=irq_save();
	uintn_t masked_interrupts=irq_save();
	__asm__ volatile("mrs %0,sctlr_el1; mrs %1,par_el1; mrs %2,ttbr1_el1":"=r"(sctlr_before),"=r"(par_before),"=r"(ttbr_before));
	int got_before=hyp_get_info(&before);
	uint64_t par=0;
	int result=arm64_stage2_probe(second,TEST_IPA,false,&par);
	int got_after=hyp_get_info(&after);
	__asm__ volatile("mrs %0,sctlr_el1; mrs %1,par_el1; mrs %2,ttbr1_el1":"=r"(sctlr_after),"=r"(par_after),"=r"(ttbr_after));
	uintn_t interrupts_after=irq_save();
	// each irq_save() counts the CPU as atomic until its own restore
	irq_restore(interrupts_after);
	irq_restore(masked_interrupts);
	irq_restore(interrupts);
	check(!result&&!got_before&&!got_after,"bounded diagnostic returns to the original host execution context");
	check(sctlr_before==sctlr_after&&ttbr_before==ttbr_after&&par_before==par_after,"diagnostic restores host MMU and PAR registers exactly");
	check(before.hcr==after.hcr&&before.sctlr==after.sctlr,"diagnostic restores the original EL2 control state");
	check(interrupts_after==masked_interrupts,"nested diagnostic preserves the caller's masked interrupt state");
	log_debug("ARM64 Stage-2 hardware checks complete");
}

static void width_case(mm_pinned_region*backing,unsigned bits){
	virt_memory*memory=virt_memory_create(bits);
	virt_memory_slot slot={.address=UINT64_C(1)<<(bits-1),.size=PAGE_SIZE,.access=VIRT_MEMORY_READ,.backing=backing};
	virt_memory_view*view=NULL;
	arm64_stage2*stage2=NULL;
	uintn_t physical=0;
	uint64_t high=slot.address,last=(UINT64_C(1)<<bits)-PAGE_SIZE;
	if(!check(memory!=NULL,"create a wider IPA fixture"))goto done;
	if(!check(!virt_memory_set_slot(memory,0,&slot),"publish a guest address above the level-one root range"))goto done;
	slot.address=TEST_IPA;
	slot.offset=PAGE_SIZE;
	if(!check(!virt_memory_set_slot(memory,1,&slot),"publish low RAM beside the high guest page"))goto done;
	slot.address=last;
	if(!check(!virt_memory_set_slot(memory,2,&slot),"publish the final page of the wider IPA space"))goto done;
	view=virt_memory_acquire(memory);
	stage2=arm64_stage2_create(view);
	if(!stage2&&errno==ENOTSUP){
		log_debug("ARM64 Stage-2 width %u exceeds this CPU's IPA limit",bits);
		goto done;
	}
	if(!check(stage2!=NULL,"build an architectural root for a supported IPA width"))goto done;
	size_t alignment=bits<=43?(size_t)PAGE_SIZE<<(bits-39):PAGE_SIZE;
	check(!(arm64_stage2_root(stage2)&(alignment-1)),"root allocation satisfies concatenated-table alignment");
	check(
		!arm64_stage2_lookup(stage2,high,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing),
		"wide software walk preserves high IPA bits"
	);
	check(
		!arm64_stage2_lookup(stage2,TEST_IPA,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing)+PAGE_SIZE,
		"wide root keeps low and high physical mappings independent"
	);
	check(
		!arm64_stage2_lookup(stage2,last+31,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing)+PAGE_SIZE+31,
		"wide root translates its final table entry with byte offsets"
	);
	check(arm64_stage2_lookup(stage2,0,VIRT_MEMORY_READ,&physical)==EFAULT,"high IPA does not alias low guest memory");
	if(hyp_is_available()){
		check(hardware_address(stage2,high,mm_pinned_phys(backing),false),"real Stage-2 walker preserves the high IPA");
		check(hardware_address(stage2,TEST_IPA,mm_pinned_phys(backing)+PAGE_SIZE,false),"real Stage-2 walker preserves separate low RAM");
		check(hardware_address(stage2,last,mm_pinned_phys(backing)+PAGE_SIZE,false),"real Stage-2 walker reaches the final root entry");
		log_debug("ARM64 Stage-2 width %u hardware checks complete",bits);
	}
	rearm_test(stage2,high,mm_pinned_phys(backing));
done:
	arm64_stage2_unref(stage2);
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
}

static void resized_view_test(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(0);
	virt_memory_view*old=NULL,*grown=NULL,*mapped=NULL;
	arm64_stage2*stage2=NULL;
	if(!check(memory&&backing,"prepare real backing for a grown Stage-2 source view"))goto done;
	old=virt_memory_acquire(memory);
	unsigned count=VIRT_MEMORY_SLOT_COUNT+8;
	grown=virt_memory_view_resize(old,count);
	if(!check(grown!=NULL,"grow an internal Stage-2 view beyond the fixed UAPI slots"))goto done;
	virt_memory_slot slot={.address=TEST_IPA,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,.backing=backing};
	mapped=virt_memory_view_replace(grown,count-1,&slot);
	if(!check(mapped!=NULL,"authorize a page through the last dynamically added slot"))goto done;
	stage2=arm64_stage2_create(mapped);
	if(!check(stage2!=NULL,"construct Stage-2 from every slot in the grown view"))goto done;
	uintn_t physical=0;
	check(
		!arm64_stage2_lookup(stage2,TEST_IPA,slot.access,&physical)&&physical==mm_pinned_phys(backing),
		"the high slot retains exact read and execute rights in actual descriptors"
	);
	check(arm64_stage2_lookup(stage2,TEST_IPA,VIRT_MEMORY_WRITE,&physical)==EACCES,"a dynamically added executable page stays read-only");
	if(hyp_is_available()){
		check(hardware_address(stage2,TEST_IPA,mm_pinned_phys(backing),false),"the physical EL2 walker reaches a dynamically added slot");
		check(hardware_fault(stage2,TEST_IPA,true),"the physical EL2 walker enforces the high slot's write protection");
	}
done:
	arm64_stage2_unref(stage2);
	virt_memory_view_unref(mapped);
	virt_memory_view_unref(grown);
	virt_memory_view_unref(old);
	mm_pinned_unref(backing);
	virt_memory_unref(memory);
}

static int stage2_selftest(void){
	virt_memory*memory=virt_memory_create(32);
	mm_pinned_region*backing=mm_pinned_alloc(1);
	virt_memory_view*view=NULL;
	arm64_stage2*first=NULL,*second=NULL;
	uintn_t physical=0;
	uint64_t probe=0;
	passed=failed=0;
	resized_view_test();
	virt_memory_slot slot={.address=TEST_IPA,.size=PAGE_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,.backing=backing};
	if(!check(memory&&backing,"prepare an EFI-independent VM memory fixture"))goto done;
	check(!arm64_stage2_create(NULL)&&errno==EINVAL,"Stage-2 requires an owned memory view");
	if(!check(!virt_memory_set_slot(memory,0,&slot),"authorize one read-only executable guest page"))goto done;
	slot.address=TEST_BOUNDARY-PAGE_SIZE;
	slot.size=2*PAGE_SIZE;
	slot.access=VIRT_MEMORY_READ;
	if(!check(!virt_memory_set_slot(memory,1,&slot),"authorize a range crossing the one-gigabyte table boundary"))goto done;
	view=virt_memory_acquire(memory);
	first=arm64_stage2_create(view);
	if(!check(first!=NULL,"construct native Stage-2 tables from pinned slots"))goto done;
	virt_memory_view_unref(view);
	view=NULL;
	check(
		!arm64_stage2_lookup(first,TEST_IPA+37,VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,&physical)&&physical==mm_pinned_phys(backing)+37,
		"software descriptor walk preserves byte offsets and executable rights"
	);
	check(arm64_stage2_lookup(first,TEST_IPA,VIRT_MEMORY_WRITE,&physical)==EACCES,"Stage-2 read-only bits are independent of Stage-1 AP bits");
	check(arm64_stage2_lookup(first,TEST_BOUNDARY,VIRT_MEMORY_EXECUTE,&physical)==EACCES,"data mappings have Stage-2 execute-never set");
	check(arm64_stage2_lookup(first,TEST_HOLE,VIRT_MEMORY_READ,&physical)==EFAULT,"unassigned guest RAM is absent");
	check(arm64_stage2_lookup(first,UINT64_C(1)<<32,VIRT_MEMORY_READ,&physical)==EFAULT,"high bits cannot alias a smaller IPA space");
	check(arm64_stage2_lookup(first,TEST_IPA,1U<<31,&physical)==EINVAL,"reject unknown access modes");
	check(arm64_stage2_probe(first,UINT64_C(1)<<32,false,&probe)==EINVAL,"diagnostic rejects an out-of-range IPA before entering EL2");
	slot=(virt_memory_slot){
		.address=TEST_IPA,
		.size=PAGE_SIZE,
		.offset=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,
		.backing=backing,
	};
	if(!check(!virt_memory_set_slot(memory,0,&slot),"publish a replacement while retaining old native tables"))goto done;
	view=virt_memory_acquire(memory);
	second=arm64_stage2_create(view);
	if(!check(second!=NULL,"construct a separate root for the replacement"))goto done;
	check(arm64_stage2_root(first)!=arm64_stage2_root(second),"different snapshots own different hardware roots");
	check(
		!arm64_stage2_lookup(first,TEST_IPA,VIRT_MEMORY_READ,&physical)&&physical==mm_pinned_phys(backing),
		"old hardware root retains the original physical target"
	);
	hardware_tests(first,second,mm_pinned_phys(backing));
	rearm_test(first,TEST_IPA,mm_pinned_phys(backing));
	static const unsigned widths[]={40,42,43,44,48};
	for(unsigned index=0;index<ARRAY_SIZE(widths);index++)width_case(backing,widths[index]);
	virt_memory_unref(memory);
	memory=NULL;
	virt_memory_view_unref(view);
	view=NULL;
	physical=mm_pinned_phys(backing);
	mm_pinned_unref(backing);
	backing=NULL;
	uintn_t translated=0;
	check(
		!arm64_stage2_lookup(second,TEST_IPA,VIRT_MEMORY_WRITE,&translated)&&translated==physical+PAGE_SIZE,
		"native tables keep backing alive after the memory owner and all public snapshots are gone"
	);
	if(hyp_is_available())check(hardware_address(second,TEST_IPA,physical+PAGE_SIZE,true),"hardware can still translate the retained backing");
	arm64_stage2_unref(arm64_stage2_ref(second));
done:
	arm64_stage2_unref(second);
	arm64_stage2_unref(first);
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
	mm_pinned_unref(backing);
	log_info("ARM64 Stage-2 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_stage2,"virt-stage2","owned ARM64 Stage-2 translation and isolation",stage2_selftest,SELFTEST_DEFAULT);
