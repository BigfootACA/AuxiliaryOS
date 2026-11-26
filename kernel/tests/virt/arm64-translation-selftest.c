/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-translation-test"
#include<kernel/virt/vm.h>
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<string.h>

#define TRANSLATION_RAM UINT64_C(0x10000000)
#define TRANSLATION_ORDER 9U
#define TRANSLATION_SIZE ((size_t)PAGE_SIZE<<TRANSLATION_ORDER)
#define TRANSLATION_SCTLR UINT64_C(0x30d01805)
#define TRANSLATION_QUANTUM_US 1000U
#define TRANSLATION_MAX_EVENTS 64U

enum translation_test_constant{
	TRANSLATION_UNSUPPORTED_FLAG=1U<<31,
	TRANSLATION_DATA_ABORT=0x24,
};

extern char native_translation_start[],native_translation_end[],native_translation_first[];
extern char native_translation_changed[],native_translation_changed_write[],native_translation_loop[];
extern char native_translation_pou[],native_translation_pou_ic[],native_translation_pou_read[],native_translation_setway[];

static unsigned passed,failed;

static bool check(bool result,const char*description){
	if(result)passed++;
	else failed++,log_error("FAIL: %s",description);
	return result;
}

static uint64_t address(const char*entry){
	return TRANSLATION_RAM+(entry-native_translation_start);
}

static int execute(virt_vcpu*vcpu,unsigned flags,bool complete,virt_exit*exit){
	for(unsigned attempt=0;attempt<TRANSLATION_MAX_EVENTS;attempt++){
		int error=virt_vcpu_run_flags(vcpu,TRANSLATION_QUANTUM_US,flags,exit);
		if(error)return error;
		bool pending=exit->reason==VIRT_EXIT_INTERRUPT||(complete&&exit->reason==VIRT_EXIT_TIMESLICE);
		if(!pending)return 0;
	}
	return ETIMEDOUT;
}

static int translation_selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(arm64_native_engine_kind(),&info);
	if(error)return error;
	passed=failed=0;
	if(!check(info.features&VIRT_ENGINE_UNCHANGED_TRANSLATION_WRITES,"the real engine advertises its per-run translation policy"))return EIO;
	mm_pinned_region*ram=mm_pinned_alloc(TRANSLATION_ORDER);
	virt_vm*vm=virt_vm_create(arm64_native_engine_kind(),32);
	virt_vcpu*vcpu=vm?virt_vcpu_create(vm,0):NULL;
	if(!check(ram&&vm&&vcpu,"allocate an independent cached-S1 VM"))goto done;
	void*data=mm_pinned_data(ram);
	memcpy(data,native_translation_start,native_translation_end-native_translation_start);
	uint64_t*root=data+TRANSLATION_SIZE-2*PAGE_SIZE,*middle=data+TRANSLATION_SIZE-PAGE_SIZE;
	root[0]=(TRANSLATION_RAM+TRANSLATION_SIZE-PAGE_SIZE)|3;
	middle[(TRANSLATION_RAM>>21)&511]=TRANSLATION_RAM|UINT64_C(0x701);
	uint64_t denied=TRANSLATION_RAM+TRANSLATION_SIZE;
	middle[(denied>>21)&511]=denied|UINT64_C(0x701);
	virt_memory_slot slot={
		.address=TRANSLATION_RAM,
		.size=TRANSLATION_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=ram,
	};
	if(!check(!virt_vm_update_slot(vm,0,&slot),"publish owned backing without the separate valid S1 leaf"))goto done;
	arm64_native_state initial={0},actual={0};
	initial.pc=TRANSLATION_RAM;
	initial.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	initial.sp_el1=TRANSLATION_RAM+TRANSLATION_SIZE-2*PAGE_SIZE;
	initial.x[0]=TRANSLATION_RAM+PAGE_SIZE;
	initial.sys[NATIVE_SCTLR]=TRANSLATION_SCTLR;
	initial.sys[NATIVE_TCR]=32|(UINT64_C(1)<<23);
	initial.sys[NATIVE_TTBR0]=TRANSLATION_RAM+TRANSLATION_SIZE-2*PAGE_SIZE;
	initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	initial.sys[NATIVE_MAIR]=0xff;
	const arm64_native_sysreg registers[]={NATIVE_SCTLR,NATIVE_TCR,NATIVE_TTBR0,NATIVE_TTBR1,NATIVE_MAIR};
	uint64_t*values=data+PAGE_SIZE;
	for(unsigned i=0;i<ARRAY_SIZE(registers);i++)values[i]=initial.sys[registers[i]];
	virt_exit exit={0};
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"install the cached guest bank"))goto done;
	check(virt_vcpu_run_flags(vcpu,TRANSLATION_QUANTUM_US,TRANSLATION_UNSUPPORTED_FLAG,&exit)==EINVAL,"reject unknown policy bits");
	error=execute(vcpu,0,true,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&
		actual.pc==address(native_translation_first),
		"default entry preserves the first identical-write exit and its original PC"
	);
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"reset the real guest before opting in"))goto done;
	error=execute(vcpu,VIRT_RUN_UNCHANGED_TRANSLATION_WRITES,true,&exit);
	if(check(!error&&exit.reason==VIRT_EXIT_HVC&&(exit.arm64.esr&UINT16_MAX)==HYP_HVC_IMM,"all five unchanged writes complete before HVC")){
		if(check(!virt_vcpu_get_state(vcpu,&actual,sizeof(actual)),"read the real guest bank after native writes")){
			for(unsigned i=0;i<ARRAY_SIZE(registers);i++)check(
				actual.sys[registers[i]]==initial.sys[registers[i]]&&actual.x[14+i]==initial.sys[registers[i]],
				"guest MRS and retired bank agree, including the TTBR1 zero-register source"
			);
		}
	}
	initial.pc=address(native_translation_changed);
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"request an actual cache-control change"))goto done;
	error=execute(vcpu,VIRT_RUN_UNCHANGED_TRANSLATION_WRITES,true,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&
		actual.pc==address(native_translation_changed_write)&&actual.sys[NATIVE_SCTLR]==TRANSLATION_SCTLR&&
		actual.x[9]==(TRANSLATION_SCTLR^(UINT64_C(1)<<12)),
		"changed writes still exit unconsumed with the original bank and complete operand"
	);
	initial.pc=TRANSLATION_RAM;
	initial.x[1]=denied;
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"request an unauthorized Stage2 read after native writes"))goto done;
	error=execute(vcpu,VIRT_RUN_UNCHANGED_TRANSLATION_WRITES,true,&exit);
	check(
		!error&&(exit.reason==VIRT_EXIT_MMIO||exit.reason==VIRT_EXIT_FAULT)&&
		((exit.arm64.esr>>26)&63)==TRANSLATION_DATA_ABORT,
		"the translation policy does not authorize unowned physical backing"
	);
	initial.pc=address(native_translation_loop);
	initial.x[1]=0;
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"enter an endless unchanged-write loop with every DAIF mask set"))goto done;
	error=execute(vcpu,VIRT_RUN_UNCHANGED_TRANSLATION_WRITES,false,&exit);
	check(
		!error&&(exit.reason==VIRT_EXIT_SYSREG||exit.reason==VIRT_EXIT_TIMESLICE)&&
		!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&actual.x[20]>0,
		"the independent preemption deadline still ends a native-write loop"
	);
	initial.pc=TRANSLATION_RAM;
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"restore the ordinary entry contract"))goto done;
	error=execute(vcpu,0,true,&exit);
	check(!error&&exit.reason==VIRT_EXIT_SYSREG,"the optional policy never leaks into a later default run");
	initial.pc=address(native_translation_pou);
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"enter a guest PoU operation"))goto done;
	error=execute(vcpu,0,true,&exit);
	check(!error&&exit.reason==VIRT_EXIT_SYSREG,"default entry still traps PoU cache maintenance");
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"reset before enabling native guest PoU"))goto done;
	error=execute(vcpu,VIRT_RUN_ARM64_NATIVE_POU,true,&exit);
	check(!error&&exit.reason==VIRT_EXIT_HVC&&!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&
		actual.x[19]==values[0],"owned guest data and instruction PoU operations complete without an exit");
	check(virt_vcpu_run_flags(vcpu,TRANSLATION_QUANTUM_US,VIRT_RUN_ARM64_NATIVE_POU|VIRT_RUN_ARM64_NV_EL2,&exit)==EINVAL,
		"reject native guest PoU with virtual EL2");
	initial.x[0]=denied;
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"point guest PoU at an unowned Stage2 leaf"))goto done;
	error=execute(vcpu,VIRT_RUN_ARM64_NATIVE_POU,true,&exit);
	bool dc_fault=!error&&(exit.reason==VIRT_EXIT_MMIO||exit.reason==VIRT_EXIT_FAULT)&&
		((exit.arm64.esr>>26)&63)==TRANSLATION_DATA_ABORT&&exit.arm64.far==denied&&
		!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&actual.pc==initial.pc&&
		actual.x[19]==initial.x[19];
	if(dc_fault)check(true,"DC CVAU on an unmapped IPA reports a Stage-2 abort before retirement");
	else{
		/* QEMU TCG retires data cache maintenance without performing the
		 * architecturally permitted Stage-2 walk. Keep the strict hardware
		 * assertion, and on such a model prove the first real access still
		 * faults before unowned backing becomes readable.
		 */
		log_warn("CPU model retired DC CVAU without a Stage-2 walk; checking first access");
		bool blocked=!error&&(exit.reason==VIRT_EXIT_MMIO||exit.reason==VIRT_EXIT_FAULT)&&
			((exit.arm64.esr>>26)&63)==TRANSLATION_DATA_ABORT&&exit.arm64.far==denied&&
			!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&actual.x[19]==initial.x[19]&&
			(actual.pc==address(native_translation_pou_read)||
			 ((exit.arm64.esr&(1U<<8))&&(actual.pc==initial.pc||
			  actual.pc==address(native_translation_pou_ic))));
		check(blocked,"native guest PoU cannot expose unowned Stage2 backing");
	}
	initial.pc=address(native_translation_setway);
	if(!check(!virt_vcpu_set_state(vcpu,&initial,sizeof(initial)),"enter set/way with native PoU enabled"))goto done;
	error=execute(vcpu,VIRT_RUN_ARM64_NATIVE_POU,true,&exit);
	check(!error&&exit.reason==VIRT_EXIT_SYSREG&&!virt_vcpu_get_state(vcpu,&actual,sizeof(actual))&&
		actual.pc==initial.pc,"native guest PoU still traps set/way maintenance");
done:
	virt_vcpu_unref(vcpu);
	virt_vm_unref(vm);
	mm_pinned_unref(ram);
	log_info("ARM64 translation write self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virt_translation,"virt-translation","actual optional translation writes and bounded execution",translation_selftest,SELFTEST_ALLOW_ENOTSUP
);
