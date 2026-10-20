/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nv-lower-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/mm/arm64-stage1.h>
#include<kernel/mm/memory.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/virt/vm.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define LOWER_RAM UINT64_C(0x1a000000)
#define LOWER_SEED UINT64_C(0x123456789abcdef0)
#define LOWER_READ (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_LOWER_CONTROLS)
#define LOWER_WRITE (LOWER_READ|VIRT_RUN_ARM64_NV_LOWER_WRITES)
#define LOWER_GROUP VIRT_STATE_GROUP_ARM64_NV_LOWER

typedef enum lower_fixture_constant{
	LOWER_ORDER=3,
	LOWER_ROOT=5,
	LOWER_MIDDLE=6,
	LOWER_LEAF=7,
	LOWER_SLOT_SIZE=16,
	LOWER_VECTOR_OFFSET=0x200,
	LOWER_BUDGET_US=10000,
}lower_fixture_constant;

typedef enum lower_operation{
	LOWER_READ_X10,
	LOWER_WRITE_X0,
	LOWER_READ_XZR,
	LOWER_WRITE_XZR,
}lower_operation;

extern char native_nv_lower_start[],native_nv_lower_end[];
extern char native_nv_lower_sctlr[],native_nv_lower_ttbr0[],native_nv_lower_ttbr1[],native_nv_lower_tcr[],native_nv_lower_mair[];
extern char native_nv_lower_prime[],native_nv_lower_loop[],native_nv_lower_tlbi[],native_nv_lower_fault[],native_nv_lower_handler[];
extern char native_nv_lower_plain_loop[];

typedef struct lower_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial,actual;
	arm64_native_nv_lower lower;
}lower_fixture;

typedef struct lower_case{
	const char*code;
	size_t member;
}lower_case;

static const lower_case cases[]={
	{native_nv_lower_sctlr,offsetof(arm64_native_nv_lower,sctlr)},
	{native_nv_lower_ttbr0,offsetof(arm64_native_nv_lower,ttbr0)},
	{native_nv_lower_ttbr1,offsetof(arm64_native_nv_lower,ttbr1)},
	{native_nv_lower_tcr,offsetof(arm64_native_nv_lower,tcr)},
	{native_nv_lower_mair,offsetof(arm64_native_nv_lower,mair)},
};
static unsigned passed,failed;

static bool check(bool result,const char*message){
	if(result)passed++;
	else failed++,log_error("FAIL: %s",message);
	return result;
}

static uint64_t address(const char*code){
	return LOWER_RAM+(code-native_nv_lower_start);
}

static int publish(lower_fixture*f){
	virt_memory_slot slot={
		.address=LOWER_RAM,
		.size=PAGE_SIZE<<LOWER_ORDER,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=f->ram,
	};
	return virt_vm_update_slot(f->vm,0,&slot);
}

static int setup(lower_fixture*f){
	f->ram=mm_pinned_alloc(LOWER_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	if(!(f->vcpu=virt_vcpu_create(f->vm,0)))return errno?:ENOMEM;
	void*data=mm_pinned_data(f->ram);
	size_t length=native_nv_lower_end-native_nv_lower_start;
	if(length>PAGE_SIZE)return E2BIG;
	memcpy(data,native_nv_lower_start,length);
	memcpy(data+PAGE_SIZE+LOWER_VECTOR_OFFSET,native_nv_lower_handler,3*sizeof(uint32_t));
	uint64_t*root=data+LOWER_ROOT*PAGE_SIZE,*middle=data+LOWER_MIDDLE*PAGE_SIZE,*leaf=data+LOWER_LEAF*PAGE_SIZE;
	root[0]=(LOWER_RAM+LOWER_MIDDLE*PAGE_SIZE)|3;
	middle[(LOWER_RAM>>21)&511]=(LOWER_RAM+LOWER_LEAF*PAGE_SIZE)|3;
	for(unsigned i=0;i<(1U<<LOWER_ORDER);i++)leaf[i]=(LOWER_RAM+i*PAGE_SIZE)|UINT64_C(0x703);
	int error=publish(f);
	if(error)return error;
	arm64_stage1_state logical={.regime=ARM64_STAGE1_REGIME_EL2};
	logical.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I;
	logical.registers[ARM64_STAGE1_TCR]=ARM64_STAGE1_TCR_EL2_RES1|32;
	logical.registers[ARM64_STAGE1_TTBR0]=LOWER_RAM+LOWER_ROOT*PAGE_SIZE;
	logical.registers[ARM64_STAGE1_MAIR]=0xff;
	arm64_stage1_nv_registers effective;
	if((error=arm64_stage1_export_nv(&logical,&effective)))return error;
	f->initial.sys[NATIVE_SCTLR]=effective.sctlr;
	f->initial.sys[NATIVE_TCR]=effective.tcr;
	f->initial.sys[NATIVE_TTBR0]=effective.ttbr0;
	f->initial.sys[NATIVE_TTBR1]=effective.ttbr1;
	f->initial.sys[NATIVE_MAIR]=effective.mair;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_VBAR]=LOWER_RAM+PAGE_SIZE;
	f->initial.sp_el1=LOWER_RAM+LOWER_ROOT*PAGE_SIZE;
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	f->initial.x[10]=LOWER_SEED;
	f->initial.x[11]=LOWER_RAM+UINT64_C(0x100000);
	f->lower=(arm64_native_nv_lower){
		.sctlr=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1,
		.ttbr0=LOWER_RAM+2*PAGE_SIZE,
		.ttbr1=LOWER_RAM+3*PAGE_SIZE,
		.tcr=32|ARM64_STAGE1_TCR_EPD1,
		.mair=0x44,
	};
	return 0;
}

static int execute(lower_fixture*f,uint64_t pc,unsigned policy,virt_exit_reason expected,virt_exit*exit){
	f->initial.pc=pc;
	int error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
	if(!error)error=virt_vcpu_set_state_group(f->vcpu,LOWER_GROUP,&f->lower,sizeof(f->lower));
	if(error)return error;
	for(unsigned retry=0;retry<64;retry++){
		error=virt_vcpu_run_flags(f->vcpu,LOWER_BUDGET_US,policy,exit);
		if(error)return error;
		if(exit->reason==VIRT_EXIT_INTERRUPT||(exit->reason==VIRT_EXIT_TIMESLICE&&expected!=VIRT_EXIT_TIMESLICE))continue;
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static bool active_unchanged(lower_fixture*f){
	const arm64_native_sysreg regs[]={NATIVE_SCTLR,NATIVE_TTBR0,NATIVE_TTBR1,NATIVE_TCR,NATIVE_MAIR};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++)if(f->actual.sys[regs[i]]!=f->initial.sys[regs[i]])return false;
	return f->actual.sp_el1==f->initial.sp_el1;
}

static void publication_cases(lower_fixture*f){
	virt_exit exit={0};
	f->initial.x[0]=f->lower.mair;
	uint64_t pc=address(native_nv_lower_mair)+LOWER_WRITE_X0*LOWER_SLOT_SIZE;
	for(unsigned rearm=0;rearm<2;rearm++){
		int error=ETIMEDOUT;
		for(unsigned retry=0;retry<64;retry++){
			if(rearm){
				virt_memory_view*view=virt_vm_memory(f->vm);
				error=view?virt_vm_rearm_memory(f->vm,view):EFAULT;
				virt_memory_view_unref(view);
			}else error=publish(f);
			f->initial.pc=pc;
			if(!error)error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
			if(!error)error=virt_vcpu_set_state_group(f->vcpu,LOWER_GROUP,&f->lower,sizeof(f->lower));
			if(!error)error=virt_vcpu_run_flags(f->vcpu,LOWER_BUDGET_US,LOWER_WRITE,&exit);
			if(error)break;
			if(exit.reason==VIRT_EXIT_INTERRUPT||exit.reason==VIRT_EXIT_TIMESLICE)continue;
			error=virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
			break;
		}
		check(!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc,"published and rearmed memory each revoke inactive write grants");
		error=execute(f,pc,LOWER_WRITE,VIRT_EXIT_HVC,&exit);
		check(!error&&exit.reason==VIRT_EXIT_HVC&&active_unchanged(f),"fresh client validation restores only the new memory entry's grant");
	}
}

static void scalar_cases(lower_fixture*f){
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,LOWER_BUDGET_US,VIRT_RUN_ARM64_NV_LOWER_CONTROLS,&exit)==EINVAL,"lower reads require virtual EL2");
	check(
		virt_vcpu_run_flags(f->vcpu,LOWER_BUDGET_US,VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_LOWER_WRITES,&exit)==EINVAL,
		"lower writes require a complete read snapshot"
	);
	arm64_native_nv_lower actual={0},invalid=f->lower;
	check(virt_vcpu_set_state_group(f->vcpu,LOWER_GROUP,&f->lower,sizeof(f->lower)-1)==EINVAL,"lower snapshots require their exact typed size");
	invalid.tcr|=ARM64_STAGE1_TCR_HA;
	check(virt_vcpu_set_state_group(f->vcpu,LOWER_GROUP,&invalid,sizeof(invalid))==ENOTSUP,"invalid lower TCR cannot authorize identical writes");
	int error=execute(f,address(native_nv_lower_prime),LOWER_READ,VIRT_EXIT_HVC,&exit);
	check(!error&&exit.reason==VIRT_EXIT_HVC,"establish an ordinary validated memory entry before scalar grants");
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		uint64_t wanted;
		memcpy(&wanted,(const char*)&f->lower+cases[i].member,sizeof(wanted));
		f->initial.x[0]=wanted;
		for(lower_operation operation=LOWER_READ_X10;operation<=LOWER_WRITE_XZR;operation++){
			uint64_t pc=address(cases[i].code)+operation*LOWER_SLOT_SIZE;
			error=execute(f,pc,VIRT_RUN_ARM64_NV_EL2,VIRT_EXIT_SYSREG,&exit);
			check(!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc,"legacy calls retain every lower control trap");
			virt_exit_reason reason=operation==LOWER_WRITE_XZR?VIRT_EXIT_SYSREG:VIRT_EXIT_HVC;
			error=execute(f,pc,LOWER_WRITE,reason,&exit);
			check(
				!error&&exit.reason==reason&&active_unchanged(f),"snapshot assistance preserves the active bank and changed-XZR fallback"
			);
			if(reason==VIRT_EXIT_HVC)check(
				f->actual.x[10]==(operation==LOWER_READ_X10?wanted:LOWER_SEED),"reads and read-XZR use only the inactive snapshot"
			);
		}
		uint64_t pc=address(cases[i].code)+LOWER_WRITE_X0*LOWER_SLOT_SIZE;
		error=execute(f,pc,LOWER_READ,VIRT_EXIT_SYSREG,&exit);
		check(!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc,"a read lease never bypasses first-write notification");
		f->initial.x[0]=wanted^UINT64_C(0x10000);
		error=execute(f,pc,LOWER_WRITE,VIRT_EXIT_SYSREG,&exit);
		check(
			!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc&&active_unchanged(f),"changed lower controls retain their original PC"
		);
	}
	check(
		!virt_vcpu_get_state_group(f->vcpu,LOWER_GROUP,&actual,sizeof(actual))&&!memcmp(&actual,&f->lower,sizeof(actual)),
		"reads and acknowledged unchanged writes leave the immutable snapshot untouched"
	);
}

static void boundary_cases(lower_fixture*f){
	virt_exit exit={0};
	arm64_native_nv_lower saved=f->lower;
	f->lower.sctlr=ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1;
	f->lower.ttbr0=f->lower.ttbr1=f->lower.mair=0;
	const char*zero[]={native_nv_lower_sctlr,native_nv_lower_ttbr0,native_nv_lower_ttbr1,native_nv_lower_mair};
	for(unsigned i=0;i<ARRAY_SIZE(zero);i++){
		int error=execute(f,address(zero[i])+LOWER_WRITE_XZR*LOWER_SLOT_SIZE,LOWER_WRITE,VIRT_EXIT_HVC,&exit);
		check(!error&&exit.reason==VIRT_EXIT_HVC&&active_unchanged(f),"XZR completes only when the normalized inactive value is unchanged");
	}
	f->lower=saved;
	int error=execute(f,address(native_nv_lower_tlbi),LOWER_WRITE,VIRT_EXIT_SYSREG,&exit);
	check(!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_lower_tlbi),"lower TLBI remains synchronous frontend work");
	error=execute(f,address(native_nv_lower_fault),LOWER_WRITE,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==LOWER_RAM+PAGE_SIZE+LOWER_VECTOR_OFFSET&&
		(f->actual.sys[NATIVE_SPSR]&31)==ARM64_NATIVE_PSTATE_EL1H&&f->actual.sys[NATIVE_ELR]==address(native_nv_lower_fault),
		"a real hardware exception is adopted before a handler reads the inactive snapshot"
	);
	uint64_t start=timer_read_milliseconds();
	error=execute(f,address(native_nv_lower_loop),LOWER_WRITE,VIRT_EXIT_TIMESLICE,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&timer_read_milliseconds()-start<1000&&active_unchanged(f),
		"masked read/write loops retain their independent deadline and active controls"
	);
	start=timer_read_milliseconds();
	error=execute(f,address(native_nv_lower_plain_loop),0,VIRT_EXIT_TIMESLICE,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&timer_read_milliseconds()-start<1000&&active_unchanged(f),
		"ordinary EL1 TLBI loops preserve deadline arbitration without any NV assistance policy"
	);
	error=execute(f,address(native_nv_lower_tlbi),VIRT_RUN_ARM64_NV_EL2,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_lower_tlbi),
		"a new entry clears the old assistance deadline disposition"
	);
}

static int selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error==ENOTSUP?ENODEV:error;
	if(!(info.features&VIRT_ENGINE_ARM64_NV_LOWER_CONTROLS))return ENODEV;
	passed=failed=0;
	lower_fixture*f=zalloc(sizeof(*f));
	if(!check(f!=NULL,"allocate an isolated lower-control fixture"))return ENOMEM;
	if(check(!setup(f),"build independent active mappings and an inactive EL1 control snapshot")){
		hyp_info before={0},after={0};
		(void)hyp_get_info(&before);
		publication_cases(f);
		scalar_cases(f);
		boundary_cases(f);
		(void)hyp_get_info(&after);
		check(!memcmp(&before,&after,sizeof(before)),"lower snapshots cannot modify host monitor controls");
	}
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 NV lower control self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nv_lower,"virt-nv-lower","leased inactive virtual EL1 controls",selftest,SELFTEST_ALLOW_ENODEV);
