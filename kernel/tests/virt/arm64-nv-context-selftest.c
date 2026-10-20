/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nv-context-test"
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

#define CONTEXT_RAM UINT64_C(0x19000000)
#define CONTEXT_SEED UINT64_C(0x123456789abcdef0)
#define CONTEXT_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_CONTEXT)
#define CONTEXT_GROUP VIRT_STATE_GROUP_ARM64_NV_CONTEXT

typedef enum context_fixture_constant{
	CONTEXT_ORDER=3,
	CONTEXT_ROOT=5,
	CONTEXT_MIDDLE=6,
	CONTEXT_LEAF=7,
	CONTEXT_SLOT_SIZE=16,
	CONTEXT_VECTOR_OFFSET=0x200,
	CONTEXT_BUDGET_US=10000,
}context_fixture_constant;

typedef enum context_operation{
	CONTEXT_READ,
	CONTEXT_WRITE,
	CONTEXT_READ_XZR,
	CONTEXT_WRITE_XZR,
}context_operation;

extern char native_nv_context_start[],native_nv_context_end[];
extern char native_nv_context_hcr[],native_nv_context_sp1[],native_nv_context_elr[],native_nv_context_spsr[];
extern char native_nv_context_esr[],native_nv_context_far[],native_nv_context_loop[],native_nv_context_fault[];
extern char native_nv_context_handler[],native_nv_context_lower[];

typedef struct context_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial,actual;
	arm64_native_nv_context expected,actual_context;
}context_fixture;

typedef struct context_case{
	const char*code;
	size_t member;
}context_case;

static const context_case cases[]={
	{native_nv_context_hcr,offsetof(arm64_native_nv_context,hcr)},
	{native_nv_context_sp1,offsetof(arm64_native_nv_context,sp_el1)},
	{native_nv_context_elr,offsetof(arm64_native_nv_context,elr)},
	{native_nv_context_spsr,offsetof(arm64_native_nv_context,spsr)},
	{native_nv_context_esr,offsetof(arm64_native_nv_context,esr)},
	{native_nv_context_far,offsetof(arm64_native_nv_context,far)},
};
static unsigned passed,failed;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static uint64_t address(const char*code){
	return CONTEXT_RAM+(code-native_nv_context_start);
}

static int set_group(context_fixture*f,const arm64_native_nv_context*value){
	return virt_vcpu_set_state_group(f->vcpu,CONTEXT_GROUP,value,sizeof(*value));
}

static int get_group(context_fixture*f){
	return virt_vcpu_get_state_group(f->vcpu,CONTEXT_GROUP,&f->actual_context,sizeof(f->actual_context));
}

static int setup(context_fixture*f){
	f->ram=mm_pinned_alloc(CONTEXT_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	if(!(f->vcpu=virt_vcpu_create(f->vm,0)))return errno?:ENOMEM;
	void*data=mm_pinned_data(f->ram);
	size_t length=native_nv_context_end-native_nv_context_start;
	if(length>PAGE_SIZE)return E2BIG;
	memcpy(data,native_nv_context_start,length);
	memcpy(data+PAGE_SIZE+CONTEXT_VECTOR_OFFSET,native_nv_context_handler,3*sizeof(uint32_t));
	uint64_t*root=data+CONTEXT_ROOT*PAGE_SIZE,*middle=data+CONTEXT_MIDDLE*PAGE_SIZE,*leaf=data+CONTEXT_LEAF*PAGE_SIZE;
	root[0]=(CONTEXT_RAM+CONTEXT_MIDDLE*PAGE_SIZE)|3;
	middle[(CONTEXT_RAM>>21)&511]=(CONTEXT_RAM+CONTEXT_LEAF*PAGE_SIZE)|3;
	for(unsigned i=0;i<(1U<<CONTEXT_ORDER);i++)leaf[i]=(CONTEXT_RAM+i*PAGE_SIZE)|UINT64_C(0x703);
	virt_memory_slot slot={
		.address=CONTEXT_RAM,
		.size=PAGE_SIZE<<CONTEXT_ORDER,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=f->ram,
	};
	int error=virt_vm_update_slot(f->vm,0,&slot);
	if(error)return error;
	arm64_stage1_state logical={.regime=ARM64_STAGE1_REGIME_EL2};
	logical.registers[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I;
	logical.registers[ARM64_STAGE1_TCR]=ARM64_STAGE1_TCR_EL2_RES1|32;
	logical.registers[ARM64_STAGE1_TTBR0]=CONTEXT_RAM+CONTEXT_ROOT*PAGE_SIZE;
	logical.registers[ARM64_STAGE1_MAIR]=0xff;
	arm64_stage1_nv_registers effective;
	if((error=arm64_stage1_export_nv(&logical,&effective)))return error;
	f->initial.sys[NATIVE_SCTLR]=effective.sctlr;
	f->initial.sys[NATIVE_TCR]=effective.tcr;
	f->initial.sys[NATIVE_TTBR0]=effective.ttbr0;
	f->initial.sys[NATIVE_TTBR1]=effective.ttbr1;
	f->initial.sys[NATIVE_MAIR]=effective.mair;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_VBAR]=CONTEXT_RAM+PAGE_SIZE;
	f->initial.sp_el1=CONTEXT_RAM+CONTEXT_ROOT*PAGE_SIZE;
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	f->initial.x[0]=CONTEXT_SEED;
	f->initial.x[10]=CONTEXT_SEED;
	f->initial.x[11]=CONTEXT_RAM+UINT64_C(0x100000);
	f->expected=(arm64_native_nv_context){
		.hcr=ARM64_NV_CONTEXT_HCR_RW|ARM64_NV_CONTEXT_HCR_TGE,
		.sp_el1=CONTEXT_SEED+1,
		.elr=CONTEXT_SEED+2,
		.spsr=CONTEXT_SEED+3,
		.esr=CONTEXT_SEED+4,
		.far=CONTEXT_SEED+5,
	};
	return 0;
}

static int execute(context_fixture*f,uint64_t pc,unsigned policy,virt_exit_reason expected,virt_exit*exit){
	f->initial.pc=pc;
	int error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
	if(!error)error=set_group(f,&f->expected);
	if(error)return error;
	for(unsigned retry=0;retry<64;retry++){
		error=virt_vcpu_run_flags(f->vcpu,CONTEXT_BUDGET_US,policy,exit);
		if(error)return error;
		if(exit->reason==VIRT_EXIT_INTERRUPT||(exit->reason==VIRT_EXIT_TIMESLICE&&expected!=VIRT_EXIT_TIMESLICE))continue;
		error=virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
		if(!error)error=get_group(f);
		return error;
	}
	return ETIMEDOUT;
}

static void api_cases(context_fixture*f){
	check(!get_group(f)&&f->actual_context.hcr==ARM64_NV_CONTEXT_HCR_RW&&!f->actual_context.sp_el1,"new groups have architectural reset state");
	check(virt_vcpu_get_state_group(f->vcpu,(virt_state_group)0,&f->actual_context,sizeof(f->actual_context))==ENOTSUP,"unknown groups are rejected");
	check(virt_vcpu_set_state_group(f->vcpu,CONTEXT_GROUP,&f->expected,sizeof(f->expected)-1)==EINVAL,"group size must match exactly");
	check(virt_vcpu_get_state_group(f->vcpu,CONTEXT_GROUP,NULL,sizeof(f->actual_context))==EINVAL,"NULL group outputs are rejected");
	check(
		!set_group(f,&f->expected)&&!get_group(f)&&!memcmp(&f->actual_context,&f->expected,sizeof(f->expected)),
		"typed group round trip preserves all fields"
	);
	arm64_native_nv_context invalid=f->expected;
	invalid.hcr|=1;
	check(
		set_group(f,&invalid)==EINVAL&&!get_group(f)&&!memcmp(&f->actual_context,&f->expected,sizeof(f->expected)),
		"invalid HCR leaves the group unchanged"
	);
	invalid.hcr=0;
	check(set_group(f,&invalid)==EINVAL,"snapshots must include mandatory AArch64 RW");
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,CONTEXT_BUDGET_US,VIRT_RUN_ARM64_NV_CONTEXT,&exit)==EINVAL,"context assistance requires NV at admission");
}

static void register_cases(context_fixture*f){
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++)for(context_operation operation=CONTEXT_READ;operation<=CONTEXT_WRITE_XZR;operation++){
		uint64_t pc=address(cases[i].code)+operation*CONTEXT_SLOT_SIZE;
		bool write=operation==CONTEXT_WRITE||operation==CONTEXT_WRITE_XZR;
		f->initial.x[0]=i?CONTEXT_SEED+0x100:ARM64_NV_CONTEXT_HCR_TGE;
		virt_exit exit={0};
		int error=execute(f,pc,VIRT_RUN_ARM64_NV_EL2,VIRT_EXIT_SYSREG,&exit);
		check(
			!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc&&!memcmp(&f->actual_context,&f->expected,sizeof(f->expected)),
			"opt-out preserves the original instruction and private context"
		);
		error=execute(f,pc,CONTEXT_POLICY,VIRT_EXIT_HVC,&exit);
		if(!check(!error&&exit.reason==VIRT_EXIT_HVC&&f->actual.pc==pc+8,"assisted context instructions reach real HVC continuation"))continue;
		arm64_native_nv_context wanted=f->expected;
		uint64_t value;
		memcpy(&value,(const char*)&wanted+cases[i].member,sizeof(value));
		if(write){
			value=operation==CONTEXT_WRITE_XZR?0:f->initial.x[0];
			if(!i)value|=ARM64_NV_CONTEXT_HCR_RW;
			memcpy((char*)&wanted+cases[i].member,&value,sizeof(value));
		}
		check(!memcmp(&f->actual_context,&wanted,sizeof(wanted)),"only the selected private bank field changes");
		check(
			f->actual.x[10]==(operation==CONTEXT_READ?value:CONTEXT_SEED)&&f->actual.x[0]==f->initial.x[0],
			"saved operands and XZR semantics are exact"
		);
		check(
			f->actual.sp_el1==f->initial.sp_el1&&!f->actual.sys[NATIVE_SPSR]&&!f->actual.sys[NATIVE_ELR],
			"private writes never change physical active stack or exception banks"
		);
	}
	f->initial.x[0]=1;
	virt_exit exit={0};
	uint64_t pc=address(native_nv_context_hcr)+CONTEXT_WRITE*CONTEXT_SLOT_SIZE;
	int error=execute(f,pc,CONTEXT_POLICY,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==pc&&!memcmp(&f->actual_context,&f->expected,sizeof(f->expected)),
		"unsupported HCR controls keep their original full exit"
	);
	error=execute(f,address(native_nv_context_lower),CONTEXT_POLICY,VIRT_EXIT_SYSREG,&exit);
	check(!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_context_lower),"named lower exception banks retain client handling");
}

static void exception_cases(context_fixture*f){
	virt_exit exit={0};
	int error=execute(f,address(native_nv_context_fault),CONTEXT_POLICY,VIRT_EXIT_SYSREG,&exit);
	uint64_t vector=CONTEXT_RAM+PAGE_SIZE+CONTEXT_VECTOR_OFFSET;
	bool valid=!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==vector&&
		(f->actual.sys[NATIVE_SPSR]&31)==ARM64_NATIVE_PSTATE_EL1H&&f->actual.sys[NATIVE_ELR]==address(native_nv_context_fault);
	if(!check(valid,"a real NV Data Abort exits before the handler can consume its shadow ELR read"))return;
	check(!memcmp(&f->actual_context,&f->expected,sizeof(f->expected)),"pending hardware exceptions cannot overwrite private shadows");
	arm64_native_nv_context adopted=f->expected;
	adopted.elr=f->actual.sys[NATIVE_ELR];
	adopted.spsr=(f->actual.sys[NATIVE_SPSR]&~UINT64_C(15))|9;
	adopted.esr=f->actual.sys[NATIVE_ESR];
	adopted.far=f->actual.sys[NATIVE_FAR];
	f->actual.sys[NATIVE_SPSR]=0;
	f->actual.sys[NATIVE_ELR]=0;
	error=virt_vcpu_set_state(f->vcpu,&f->actual,sizeof(f->actual));
	if(!error)error=set_group(f,&adopted);
	for(unsigned retry=0;!error&&retry<64;retry++){
		error=virt_vcpu_run_flags(f->vcpu,CONTEXT_BUDGET_US,CONTEXT_POLICY,&exit);
		if(exit.reason!=VIRT_EXIT_INTERRUPT&&exit.reason!=VIRT_EXIT_TIMESLICE)break;
	}
	if(!error)error=virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	check(!error&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[10]==adopted.elr,"the same real handler resumes after explicit hardware-bank adoption");
}

static void lifecycle_cases(context_fixture*f){
	virt_vcpu*other=virt_vcpu_create(f->vm,1);
	if(check(other!=NULL,"allocate an independent context on the same VM")){
		arm64_native_nv_context separate={0};
		check(
			!virt_vcpu_get_state_group(other,CONTEXT_GROUP,&separate,sizeof(separate))&&
			separate.hcr==ARM64_NV_CONTEXT_HCR_RW&&!separate.sp_el1,"another vCPU cannot inherit private register state"
		);
		virt_vcpu*original=f->vcpu;
		f->vcpu=other;
		f->initial.x[0]=CONTEXT_SEED+0x200;
		virt_exit other_exit={0};
		int other_error=execute(
			f,address(native_nv_context_sp1)+CONTEXT_WRITE*CONTEXT_SLOT_SIZE,CONTEXT_POLICY,VIRT_EXIT_HVC,&other_exit
		);
		check(
			!other_error&&other_exit.reason==VIRT_EXIT_HVC&&f->actual_context.sp_el1==f->initial.x[0],
			"the second vCPU executes its own private stack write"
		);
		f->vcpu=original;
		check(!get_group(f)&&f->actual_context.sp_el1!=f->initial.x[0],"another vCPU's real execution cannot overwrite the first group");
		virt_vcpu_unref(other);
	}
	virt_exit exit={0};
	uint64_t start=timer_read_milliseconds();
	int error=execute(f,address(native_nv_context_loop),CONTEXT_POLICY,VIRT_EXIT_TIMESLICE,&exit);
	uint64_t elapsed=timer_read_milliseconds()-start;
	bool bounded=!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&elapsed<1000;
	if(!bounded)log_error(
		"NV_CONTEXT_DEADLINE: errno%d exit%u PC0x%llx iterations%llu elapsed%llu PSTATE0x%llx",
		error,exit.reason,(unsigned long long)f->actual.pc,(unsigned long long)f->actual.x[20],
		(unsigned long long)elapsed,(unsigned long long)f->actual.pstate
	);
	check(bounded,"masked private-bank loops retain independent preemption");
	virt_vcpu_stop(f->vcpu);
	check(!set_group(f,&f->expected),"stopped vCPU context remains writable without rearming execution");
	error=virt_vcpu_run_flags(f->vcpu,CONTEXT_BUDGET_US,CONTEXT_POLICY,&exit);
	check(!error&&exit.reason==VIRT_EXIT_CANCELLED,"setting an optional group does not clear cancellation");
	check(!virt_vm_stop(f->vm)&&set_group(f,&f->expected)==ESHUTDOWN,"stopped VM refuses state-group writes");
}

static int selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error==ENOTSUP?ENODEV:error;
	if(!(info.features&VIRT_ENGINE_ARM64_NV_CONTEXT))return ENODEV;
	passed=failed=0;
	context_fixture*f=zalloc(sizeof(*f));
	if(!check(f!=NULL,"allocate isolated NV context fixture"))return ENOMEM;
	if(check(!setup(f),"install genuine S1 and S2 mappings for context execution")){
		hyp_info before={0},after={0};
		(void)hyp_get_info(&before);
		api_cases(f);
		register_cases(f);
		exception_cases(f);
		lifecycle_cases(f);
		(void)hyp_get_info(&after);
		check(!memcmp(&before,&after,sizeof(before)),"private HCR writes preserve real monitor control registers");
	}
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 NV context self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nv_context,"virt-nv-context","private native virtual EL2 state groups",selftest,SELFTEST_ALLOW_ENODEV);
