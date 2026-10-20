/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nv-at-fault-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/virt/vm.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/arm64-stage1.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/mm/cache.h>
#include<libfdt.h>
#include"../../virt/arm64/native-objects.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define FAULT_RAM UINT64_C(0x1c000000)
#define FAULT_ALIAS (UINT64_C(1)<<39)
#define FAULT_SCTLR UINT64_C(0x30d01805)
#define FAULT_DESCRIPTOR UINT64_C(0x703)
#define FAULT_PAR_SEED UINT64_C(0xff00000012345000)
#define FAULT_PAR_FIXED (UINT64_C(1)|(UINT64_C(1)<<11))
#define FAULT_REGISTER_SEED UINT64_C(0x123456789abcdef0)
#define FAULT_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT|VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS)
#define LEGACY_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT)

typedef enum fault_fixture_constant{
	FAULT_ORDER=4,
	FAULT_PAGES=1U<<FAULT_ORDER,
	FAULT_READONLY=2,
	FAULT_DATA=3,
	FAULT_ROOT=8,
	FAULT_CODE_L1=9,
	FAULT_CODE_L2=10,
	FAULT_CODE_L3=11,
	FAULT_ALIAS_L1=12,
	FAULT_ALIAS_L2=13,
	FAULT_ALIAS_L3=14,
	FAULT_BUDGET_US=10000,
}fault_fixture_constant;

typedef struct fault_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial,actual;
}fault_fixture;

extern char native_nv_at_start[],native_nv_at_end[],native_nv_at_read[],native_nv_at_write[];
extern char native_nv_at_zero[],native_nv_at_lower[],native_nv_at_loop[];
static unsigned passed,failed;
static bool external_abort_enabled;

REGISTER_CMDLINE(virt_at_external_abort_test){
	.key="virt_at_external_abort_test",
	.type=cmd_cb_bool,
	.target.boolean=&external_abort_enabled,
	.val_len=sizeof(external_abort_enabled),
};

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t address(const char*entry){
	return FAULT_RAM+(entry-native_nv_at_start);
}

static uint64_t*table(fault_fixture*f,unsigned page){
	return mm_pinned_data(f->ram)+page*PAGE_SIZE;
}

static int setup(fault_fixture*f){
	f->ram=mm_pinned_alloc(FAULT_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	if(!(f->vcpu=virt_vcpu_create(f->vm,0)))return errno?:ENOMEM;
	size_t size=native_nv_at_end-native_nv_at_start;
	if(size>PAGE_SIZE)return E2BIG;
	memcpy(mm_pinned_data(f->ram),native_nv_at_start,size);
	table(f,FAULT_ROOT)[0]=(FAULT_RAM+FAULT_CODE_L1*PAGE_SIZE)|3;
	table(f,FAULT_ROOT)[1]=(FAULT_RAM+FAULT_ALIAS_L1*PAGE_SIZE)|3;
	table(f,FAULT_CODE_L1)[(FAULT_RAM>>30)&511]=(FAULT_RAM+FAULT_CODE_L2*PAGE_SIZE)|3;
	table(f,FAULT_CODE_L2)[(FAULT_RAM>>21)&511]=(FAULT_RAM+FAULT_CODE_L3*PAGE_SIZE)|3;
	table(f,FAULT_ALIAS_L1)[0]=(FAULT_RAM+FAULT_ALIAS_L2*PAGE_SIZE)|3;
	table(f,FAULT_ALIAS_L2)[0]=(FAULT_RAM+FAULT_ALIAS_L3*PAGE_SIZE)|3;
	for(unsigned page=0;page<FAULT_PAGES;page++){
		table(f,FAULT_CODE_L3)[page]=(FAULT_RAM+page*PAGE_SIZE)|FAULT_DESCRIPTOR;
		table(f,FAULT_ALIAS_L3)[page]=(FAULT_RAM+page*PAGE_SIZE)|FAULT_DESCRIPTOR;
	}
	table(f,FAULT_CODE_L3)[0]|=UINT64_C(1)<<7;
	const unsigned first[]={0,FAULT_READONLY,FAULT_DATA},pages[]={FAULT_READONLY,1,FAULT_PAGES-FAULT_DATA};
	for(unsigned i=0;i<ARRAY_SIZE(first);i++){
		virt_memory_slot slot={
			.address=FAULT_RAM+first[i]*PAGE_SIZE,
			.size=pages[i]*PAGE_SIZE,
			.offset=first[i]*PAGE_SIZE,
			.access=i==1?VIRT_MEMORY_READ:VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
			.backing=f->ram,
		};
		int error=virt_vm_update_slot(f->vm,i,&slot);
		if(error)return error;
	}
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|UINT64_C(0x3c0);
	f->initial.sp_el1=FAULT_RAM+FAULT_ROOT*PAGE_SIZE;
	f->initial.sys[NATIVE_SCTLR]=FAULT_SCTLR;
	f->initial.sys[NATIVE_TCR]=16|(UINT64_C(1)<<23);
	f->initial.sys[NATIVE_TTBR0]=FAULT_RAM+FAULT_ROOT*PAGE_SIZE;
	f->initial.sys[NATIVE_MAIR]=0xff;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_PAR]=FAULT_PAR_SEED;
	f->initial.x[0]=FAULT_ALIAS+FAULT_DATA*PAGE_SIZE+37;
	f->initial.x[10]=FAULT_REGISTER_SEED;
	return 0;
}

static bool publish(fault_fixture*f){
	virt_memory_view*view=virt_vm_memory(f->vm);
	int error=virt_vm_rearm_memory(f->vm,view);
	virt_memory_view_unref(view);
	return check(!error,"publish changed S1 descriptors and retire the preceding native translations");
}

static int execute(fault_fixture*f,const char*entry,unsigned policy,virt_exit_reason expected,virt_exit*exit){
	f->initial.pc=address(entry);
	int error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
	if(error)return error;
	for(unsigned attempt=0;attempt<64;attempt++){
		error=virt_vcpu_run_flags(f->vcpu,FAULT_BUDGET_US,policy,exit);
		if(error)return error;
		if(exit->reason==VIRT_EXIT_INTERRUPT)continue;
		if(exit->reason==VIRT_EXIT_TIMESLICE&&expected!=VIRT_EXIT_TIMESLICE)continue;
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static void unhandled(fault_fixture*f,const char*entry,unsigned policy,const char*description){
	virt_exit exit={0};
	int error=execute(f,entry,policy,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(entry)&&f->actual.x[0]==f->initial.x[0]&&
		f->actual.x[10]==FAULT_REGISTER_SEED&&f->actual.sys[NATIVE_PAR]==FAULT_PAR_SEED,description
	);
}

static void completed(fault_fixture*f,const char*entry,unsigned level){
	virt_exit exit={0};
	int error=execute(f,entry,FAULT_POLICY,VIRT_EXIT_HVC,&exit);
	uint64_t expected=FAULT_PAR_FIXED|((uint64_t)(ARM64_STAGE1_TRANSLATION+level)<<1);
	bool valid=!error&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[10]==expected&&f->actual.sys[NATIVE_PAR]==expected&&
		f->actual.x[0]==f->initial.x[0];
	if(!check(valid,"actual S1 translation failure completes as a normalized fault PAR with its source preserved"))
		log_error(
			"local AT errno%d exit%u PC0x%llx PAR0x%llx expected0x%llx",error,exit.reason,
			(unsigned long long)f->actual.pc,(unsigned long long)f->actual.x[10],(unsigned long long)expected
		);
}

static void external_abort_test(fault_fixture*f){
	/* The QEMU virt map leaves0x0b000000 absent between VirtIO MMIO and
	 * the platform bus. Never issue this bus-fault injection on hardware.
	 * Corrupt only a dedicated disposable VM's S2 operand-table branch;
	 * the running code and its own S1 tables keep a separate valid branch. */
	if(!external_abort_enabled)return;
	if(!fdt_virt_address||fdt_node_check_compatible(fdt_virt_address,0,"linux,dummy-virt")){
		log_info("AT external-abort injection skipped outside the QEMU virt test platform");
		return;
	}
	const uint64_t table_ipa=UINT64_C(0x60000000),absent_page=UINT64_C(0x0b000000);
	virt_memory_view*old=virt_vm_memory(f->vm),*view=NULL;
	arm64_native_vm*vm=NULL;
	arm64_native_vcpu*vcpu=NULL;
	uint64_t*root=NULL,saved=0;
	uint64_t original=table(f,FAULT_ALIAS_L2)[0];
	virt_memory_slot slot={
		.address=table_ipa,
		.size=PAGE_SIZE,
		.offset=FAULT_ALIAS_L3*PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,
		.backing=f->ram,
	};
	view=virt_memory_view_replace(old,3,&slot);
	virt_memory_view_unref(old);
	if(!check(view!=NULL,"create a disposable S2 view with its operand table in a separate root branch"))goto done;
	vm=arm64_native_vm_create(view);
	if(!check(vm&&(vcpu=arm64_native_vcpu_create(vm,0))!=NULL,"create the isolated native AT-abort actor"))goto done;
	root=(uint64_t*)mm_phys_to_virt(arm64_stage2_root(vm->stage2));
	if(!check(((arm64_stage2_control(vm->stage2)>>6)&3)==1&&(root[1]&3)==3,"confirm a valid32-bit IPA level1 operand branch"))goto done;
	saved=root[1];
	table(f,FAULT_ALIAS_L2)[0]=table_ipa|3;
	__atomic_store_n(root+1,absent_page|3,__ATOMIC_RELEASE);
	cache_wb_data(root+1,sizeof(*root));
	arm64_native_state state=f->initial;
	state.pc=address(native_nv_at_read);
	arm64_native_exit exit={0};
	int error=arm64_native_vcpu_set_state(vcpu,&state);
	for(unsigned attempt=0;!error&&attempt<64;attempt++){
		error=arm64_native_vcpu_run_flags(vcpu,FAULT_BUDGET_US,FAULT_POLICY,&exit);
		if(exit.reason!=NATIVE_EXIT_INTERRUPT&&exit.reason!=NATIVE_EXIT_TIMESLICE)break;
	}
	if(!error)error=arm64_native_vcpu_get_state(vcpu,&f->actual);
	bool aborted=check(
		!error&&exit.reason==NATIVE_EXIT_INTERNAL&&f->actual.pc==state.pc&&f->actual.x[0]==state.x[0]&&
		f->actual.x[10]==FAULT_REGISTER_SEED&&f->actual.sys[NATIVE_PAR]==FAULT_PAR_SEED,
		"a real EL2 AT external Data Abort restores PAR and exits through the intact unconsumed guest frame"
	);
	__atomic_store_n(root+1,saved,__ATOMIC_RELEASE);
	cache_wb_data(root+1,sizeof(*root));
	saved=0;
	if(!check(!arm64_native_flush_vmid(vm->vmid),"retire the injected bad S2 branch before recovery execution"))goto done;
	error=arm64_native_vcpu_set_state(vcpu,&state);
	for(unsigned attempt=0;!error&&attempt<64;attempt++){
		error=arm64_native_vcpu_run_flags(vcpu,FAULT_BUDGET_US,FAULT_POLICY,&exit);
		if(exit.reason!=NATIVE_EXIT_INTERRUPT&&exit.reason!=NATIVE_EXIT_TIMESLICE)break;
	}
	if(!error)error=arm64_native_vcpu_get_state(vcpu,&f->actual);
	bool recovered=!error&&exit.reason==NATIVE_EXIT_HVC&&!(f->actual.x[10]&1)&&
		(f->actual.x[10]&UINT64_C(0x0000fffffffff000))==FAULT_RAM+FAULT_DATA*PAGE_SIZE;
	if(check(recovered,"the same native actor executes a successful AT after restoring its S2 branch")&&aborted)
		log_info("NV_AT_EXTERNAL_ABORT_PASS: real EL2 table-walk abort, original guest frame and successful reentry");
done:
	if(root&&saved){
		__atomic_store_n(root+1,saved,__ATOMIC_RELEASE);
		cache_wb_data(root+1,sizeof(*root));
	}
	table(f,FAULT_ALIAS_L2)[0]=original;
	arm64_native_vcpu_unref(vcpu);
	arm64_native_vm_unref(vm);
	virt_memory_view_unref(view);
}

static void cases(fault_fixture*f){
	virt_exit exit={0};
	check(
		virt_vcpu_run_flags(f->vcpu,FAULT_BUDGET_US,VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS,&exit)==EINVAL,
		"local translation-fault completion requires both existing NV and AT policies"
	);
	check(
		virt_vcpu_run_flags(f->vcpu,FAULT_BUDGET_US,VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS,&exit)==EINVAL,
		"NV without AT cannot authorize the local fault policy"
	);
	uint64_t*entries[]={table(f,FAULT_ROOT)+1,table(f,FAULT_ALIAS_L1),table(f,FAULT_ALIAS_L2),table(f,FAULT_ALIAS_L3)+FAULT_DATA};
	for(unsigned level=0;level<ARRAY_SIZE(entries);level++){
		uint64_t saved=*entries[level];
		*entries[level]=0;
		if(publish(f)){
			unhandled(f,native_nv_at_read,LEGACY_POLICY,"without the new opt-in every local translation failure still exits unchanged");
			completed(f,native_nv_at_read,level);
			completed(f,native_nv_at_write,level);
		}
		*entries[level]=saved;
		if(!publish(f))return;
	}
	uint64_t*leaf=table(f,FAULT_ALIAS_L3)+FAULT_DATA;
	uint64_t original=*leaf;
	*leaf|=UINT64_C(1)<<7;
	if(publish(f))unhandled(f,native_nv_at_write,FAULT_POLICY,"S1 permission faults retain the original client path and PAR");
	*leaf=original&~(UINT64_C(1)<<10);
	if(publish(f))unhandled(f,native_nv_at_read,FAULT_POLICY,"S1 access-flag failures are not confused with translation failures");
	*leaf=(FAULT_RAM+FAULT_READONLY*PAGE_SIZE)|FAULT_DESCRIPTOR;
	if(publish(f))unhandled(f,native_nv_at_write,FAULT_POLICY,"final S2 readonly backing cannot become a completed local S1 fault");
	*leaf=(FAULT_RAM+FAULT_PAGES*PAGE_SIZE)|FAULT_DESCRIPTOR;
	if(publish(f))unhandled(f,native_nv_at_read,FAULT_POLICY,"final S2 unmapped backing cannot become a completed local S1 fault");
	*leaf=original;
	uint64_t middle=table(f,FAULT_ALIAS_L2)[0];
	table(f,FAULT_ALIAS_L2)[0]=(FAULT_RAM+FAULT_PAGES*PAGE_SIZE)|3;
	if(publish(f))unhandled(f,native_nv_at_read,FAULT_POLICY,"S2 failure while fetching S1 tables retains its separate client path");
	table(f,FAULT_ALIAS_L2)[0]=middle;
	if(!publish(f))return;
	unhandled(f,native_nv_at_lower,FAULT_POLICY,"named lower-bank AT is never completed by the virtual EL2 policy");
	f->initial.sys[NATIVE_SCTLR]=FAULT_SCTLR&~UINT64_C(4);
	unhandled(f,native_nv_at_read,FAULT_POLICY,"uncached AT keeps the ordinary retirement and client path");
	f->initial.sys[NATIVE_SCTLR]=FAULT_SCTLR&~UINT64_C(1);
	unhandled(f,native_nv_at_read,FAULT_POLICY,"MMU-off AT keeps the ordinary retirement and client path");
	f->initial.sys[NATIVE_SCTLR]=FAULT_SCTLR;
	uint64_t source=f->initial.x[0];
	f->initial.x[0]=FAULT_REGISTER_SEED;
	completed(f,native_nv_at_zero,2);
	f->initial.x[0]=source;
	*leaf=0;
	if(!publish(f))return;
	uint64_t start=timer_read_milliseconds();
	int error=execute(f,native_nv_at_loop,FAULT_POLICY,VIRT_EXIT_TIMESLICE,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&timer_read_milliseconds()-start<1000&&
		f->actual.sys[NATIVE_PAR]==(FAULT_PAR_FIXED|((uint64_t)(ARM64_STAGE1_TRANSLATION+3)<<1)),
		"a continuous local translation-fault loop retains its original independent deadline with every guest DAIF mask set"
	);
	*leaf=original;
	external_abort_test(f);
}

static int selftest(void){
	virt_engine_info info;
	if(virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info)||!(info.features&VIRT_ENGINE_ARM64_NV_AT_TRANSLATION_FAULTS))return ENODEV;
	passed=failed=0;
	fault_fixture*f=zalloc(sizeof(*f));
	if(!check(f!=NULL,"allocate an isolated native four-level AT fixture"))return ENOMEM;
	hyp_info before={0},after={0};
	uint64_t par_before,par_after;
	__asm__ volatile("mrs %0,par_el1":"=r"(par_before));
	(void)hyp_get_info(&before);
	if(check(!setup(f),"build independent code and operand paths with nonidentity S2 backing"))cases(f);
	(void)hyp_get_info(&after);
	__asm__ volatile("mrs %0,par_el1":"=r"(par_after));
	check(!memcmp(&before,&after,sizeof(before))&&par_before==par_after,"local fault completion preserves the suspended host controls and PAR");
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 NV translation fault self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nv_at_fault,"virt-nv-at-fault","native local S1 translation failure completion",selftest,SELFTEST_ALLOW_ENODEV);
