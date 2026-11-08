/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-vhe-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/platform.h>
#include<arch/arm64/hyp.h>
#include<kernel/virt/vm.h>
#include<kernel/virt/platform.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/page.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define VHE_CODE UINT64_C(0x30000000)
#define VHE_DATA (VHE_CODE+PAGE_SIZE)

extern char native_fixture_start[],native_fixture_end[],native_fixture_basic[];
extern char native_fixture_loop[],native_fixture_load[];

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct vhe_snapshot{
	uint64_t value[25];
}vhe_snapshot;

static void snapshot(vhe_snapshot*state){
#define SAVE(_n,_reg) do { \
	__asm__ volatile(".arch armv8.1-a\n\tmrs %0,"#_reg:"=r"(state->value[_n])); \
}while(0)
	SAVE(0,hcr_el2);SAVE(1,cptr_el2);SAVE(2,mdcr_el2);
	SAVE(3,cnthctl_el2);SAVE(4,cntvoff_el2);SAVE(5,vbar_el2);
	SAVE(6,sctlr_el2);SAVE(7,tcr_el2);SAVE(8,ttbr0_el2);
	SAVE(9,ttbr1_el2);SAVE(10,mair_el2);SAVE(11,vttbr_el2);
	SAVE(12,vtcr_el2);SAVE(13,tpidr_el1);SAVE(14,tpidr_el2);
	SAVE(15,sp_el0);SAVE(16,sp_el1);SAVE(17,S3_5_C1_C0_0);
	SAVE(18,S3_5_C2_C0_0);SAVE(19,S3_5_C2_C0_1);SAVE(20,S3_5_C2_C0_2);
	SAVE(21,S3_5_C12_C0_0);SAVE(22,S3_5_C10_C2_0);
	SAVE(23,cnthp_cval_el2);SAVE(24,cnthv_cval_el2);
#undef SAVE
}

static void initial_state(arm64_native_state*state,const char*entry){
	memzero(state,sizeof(*state));
	state->pc=VHE_CODE+(entry-native_fixture_start);
	state->pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	state->sp_el0=VHE_DATA+PAGE_SIZE-32;
	state->sp_el1=VHE_DATA+PAGE_SIZE;
	state->sys[NATIVE_SCTLR]=UINT64_C(0x30d00800);
	state->sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	state->sys[NATIVE_MAIR]=0x8844;
	state->sys[NATIVE_VBAR]=VHE_CODE+0x800;
	state->sys[NATIVE_CONTEXTIDR]=0x1234;
	state->x[0]=VHE_DATA;
	state->x[1]=VHE_DATA+PAGE_SIZE;
	state->x[2]=35;
	state->x[3]=7;
}

static bool execute(virt_vcpu*vcpu,virt_exit_reason reason){
	virt_exit exit={0};
	vhe_snapshot before,after;
	int result=0;
	bool restored=true;
	for(unsigned i=0;i<64;i++){
		uintn_t flags=irq_save();
		snapshot(&before);
		result=virt_vcpu_run(vcpu,10000,&exit);
		snapshot(&after);
		restored=restored&&!memcmp(&before,&after,sizeof(before));
		irq_restore(flags);
		if(result||exit.reason!=VIRT_EXIT_INTERRUPT)break;
	}
	check(restored,"VHE guest exit restores host and lower alias banks exactly");
	if(result||exit.reason!=reason)log_error("VHE run result %d exit %u expected %u",result,exit.reason,reason);
	return !result&&exit.reason==reason;
}

static int vhe_selftest(void){
	if(!arm64_host_is_vhe())return ENOTSUP;
	passed=failed=0;
	hyp_info monitor={0};
	check(!hyp_get_info(&monitor)&&!(monitor.features&(HYP_FEATURE_JUMP|HYP_FEATURE_NV_EL2)),
		"VHE advertises only its implemented monitor services");
	virt_engine_info info={0};
	check(!virt_engine_query(VIRT_ENGINE_AUTO,&info)&&info.kind==VIRT_ENGINE_ARM64_VHE,
		"AUTO selects VHE only with an actual EL2 E2H/TGE host");
	check(info.platform&&!strcmp(info.platform->provider,"arm64-vhe")&&!virt_platform_validate(info.platform),
		"VHE publishes its registered provider Platform");
	arm64_native_state*state=zalloc(sizeof(*state));
	mm_pinned_region*ram=mm_pinned_alloc(1);
	virt_vm*vm=virt_vm_create(VIRT_ENGINE_ARM64_VHE,32);
	virt_vcpu*vcpu=NULL;
	if(!check(state&&ram&&vm,"create a VHE VM with owned guest memory"))goto done;
	memcpy(mm_pinned_data(ram),native_fixture_start,native_fixture_end-native_fixture_start);
	virt_memory_slot code={.address=VHE_CODE,.size=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,.backing=ram};
	virt_memory_slot data={.address=VHE_DATA,.size=PAGE_SIZE,.offset=PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,.backing=ram};
	if(!check(!virt_vm_update_slot(vm,0,&code)&&!virt_vm_update_slot(vm,1,&data),"install separate VHE code and data rights"))goto done;
	vcpu=virt_vcpu_create(vm,0);
	if(!check(vcpu!=NULL,"create a callable VHE vCPU"))goto done;
	initial_state(state,native_fixture_basic);
	check(!virt_vcpu_set_state(vcpu,state,sizeof(*state))&&execute(vcpu,VIRT_EXIT_HVC),"VHE executes real EL1 integer, SIMD and bank writes");
	uint64_t*output=(void*)((uint8_t*)mm_pinned_data(ram)+PAGE_SIZE);
	check(output[0]==4&&output[1]==42,"VHE guest observes EL1 and writes only its Stage-2 backing");
	initial_state(state,native_fixture_load);
	check(!virt_vcpu_set_state(vcpu,state,sizeof(*state))&&execute(vcpu,VIRT_EXIT_MMIO),"deliberate unmapped guest access restores the VHE host");
	initial_state(state,native_fixture_loop);
	check(!virt_vcpu_set_state(vcpu,state,sizeof(*state))&&execute(vcpu,VIRT_EXIT_TIMESLICE),"independent EL2 timer preempts a guest with DAIF masked");
	initial_state(state,native_fixture_basic);
	check(!virt_vcpu_set_state(vcpu,state,sizeof(*state))&&execute(vcpu,VIRT_EXIT_HVC),"VHE can run again after the fault and masked deadline");
done:
	virt_vcpu_unref(vcpu);
	virt_vm_unref(vm);
	mm_pinned_unref(ram);
	free(state);
	log_info("virt VHE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_vhe,"virt-vhe","real VHE entry and host restoration",vhe_selftest,SELFTEST_ALLOW_ENOTSUP);
