/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nested-test"
#include"arm64-nested-contract.h"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<arch/arm64/virt-fault.h>
#include<kernel/virt/vm.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define NV_RAM UINT64_C(0x10000000)
#define NV_ORDER 3U
#define NV_SIZE ((size_t)PAGE_SIZE<<NV_ORDER)
#define NV_SCTLR UINT64_C(0x30d01805)
#define NV_PAGE UINT64_C(0x703)
#define NV_UXN (UINT64_C(1)<<54)
#define NV_USER (UINT64_C(1)<<6)
#define NV_PAN (UINT64_C(1)<<NV_TEST_PAN_BIT)
#define NV_FAULT_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_FAULT_TRAPS)
#define NV_ACTIVE_ESR UINT64_C(0x96000007)
#define NV_ACTIVE_FAR UINT64_C(0x10246800)

enum nested_test_constant{
	NV_UNKNOWN_FLAG=1U<<31,
	NV_SYSREG_CLASS=0x18,
	NV_ERET_CLASS=0x1a,
	NV_INSTRUCTION_ABORT_CURRENT=0x21,
	NV_DATA_ABORT_LOWER=0x24,
	NV_DATA_ABORT_CURRENT=0x25,
	NV_PFR0_EL3_SHIFT=12,
};

extern char native_nested_start[],native_nested_end[],native_nested_probe[],native_nested_vectors[];
extern char native_nested_read_el2[],native_nested_write_el2[],native_nested_read_lower[],native_nested_read_stack[];
extern char native_nested_translate[],native_nested_tlbi[],native_nested_eret[],native_nested_load[],native_nested_spin[];
extern char native_nested_read_esr[],native_nested_write_esr[],native_nested_read_far[],native_nested_write_far[];
extern char native_nested_read_esr2[],native_nested_write_esr2[],native_nested_read_far2[],native_nested_write_far2[];
extern char native_nested_lower_sctlr[],native_nested_lower_ttbr[],native_nested_lower_tcr[],native_nested_lower_mair[];
extern char native_nested_cache[];

typedef struct nested_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial;
	arm64_native_state actual;
}nested_fixture;

typedef struct nested_host{
	uint64_t current_el,ttbr0,ttbr1,tcr,sctlr,vbar,par,cpacr,tpidr,daif,esr,far;
	hyp_info hyp;
}nested_host;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t address(const char*entry){
	return NV_RAM+(entry-native_nested_start);
}

static void host_bank(nested_host*host){
	__asm__ volatile("mrs %0,CurrentEL; mrs %1,ttbr0_el1; mrs %2,ttbr1_el1; mrs %3,tcr_el1; mrs %4,sctlr_el1":
		"=r"(host->current_el),"=r"(host->ttbr0),"=r"(host->ttbr1),"=r"(host->tcr),"=r"(host->sctlr));
	__asm__ volatile("mrs %0,vbar_el1; mrs %1,par_el1; mrs %2,cpacr_el1; mrs %3,tpidr_el1; mrs %4,daif":
		"=r"(host->vbar),"=r"(host->par),"=r"(host->cpacr),"=r"(host->tpidr),"=r"(host->daif));
	__asm__ volatile("mrs %0,esr_el1; mrs %1,far_el1":"=r"(host->esr),"=r"(host->far));
	(void)hyp_get_info(&host->hyp);
}

/* A slow emulated host can use up the budget before the guest's first exit,
 * so only a guest that spins on purpose ends with its deadline. */
static int run_until(nested_fixture*f,unsigned policy,bool deadline,virt_exit*exit){
	for(unsigned attempt=0;attempt<64;attempt++){
		int result=virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,policy,exit);
		if(result)return result;
		if(exit->reason==VIRT_EXIT_INTERRUPT||(exit->reason==VIRT_EXIT_TIMESLICE&&!deadline))continue;
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static int run(nested_fixture*f,unsigned policy,virt_exit*exit){
	return run_until(f,policy,false,exit);
}

static int prepare(nested_fixture*f,const char*entry,uint64_t pstate){
	f->initial.pc=address(entry);
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|UINT64_C(0x3c0)|pstate;
	return virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
}

static int execute(nested_fixture*f,const char*entry,unsigned policy,uint64_t pstate,virt_exit*exit){
	int result=prepare(f,entry,pstate);
	return result?:run(f,policy,exit);
}

static int spin(nested_fixture*f,unsigned policy,virt_exit*exit){
	int result=prepare(f,native_nested_spin,0);
	return result?:run_until(f,policy,true,exit);
}

static int setup(nested_fixture*f){
	f->ram=mm_pinned_alloc(NV_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	f->vcpu=virt_vcpu_create(f->vm,0);
	if(!f->vcpu)return errno?:ENOMEM;
	void*data=mm_pinned_data(f->ram);
	size_t code=native_nested_end-native_nested_start;
	if(code>2*PAGE_SIZE||address(native_nested_vectors)!=NV_RAM+PAGE_SIZE)return EINVAL;
	memcpy(data,native_nested_start,code);
	uint64_t*root=data+5*PAGE_SIZE,*middle=data+6*PAGE_SIZE,*leaf=data+7*PAGE_SIZE;
	root[0]=(NV_RAM+6*PAGE_SIZE)|3;
	middle[(NV_RAM>>21)&511]=(NV_RAM+7*PAGE_SIZE)|3;
	for(unsigned index=0;index<NV_SIZE/PAGE_SIZE+1;index++)leaf[index]=(NV_RAM+index*PAGE_SIZE)|NV_PAGE;
	*(uint64_t*)(data+2*PAGE_SIZE)=UINT64_C(0x73636f7065644e56);
	virt_memory_slot slot={.address=NV_RAM,.size=NV_SIZE,.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,.backing=f->ram};
	int result=virt_vm_update_slot(f->vm,0,&slot);
	if(result)return result;
	f->initial=(arm64_native_state){
		.pc=address(native_nested_probe),
		.sp_el1=NV_RAM+5*PAGE_SIZE,
		.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0,
	};
	f->initial.sys[NATIVE_SCTLR]=NV_SCTLR;
	f->initial.sys[NATIVE_TCR]=32|(UINT64_C(1)<<23);
	f->initial.sys[NATIVE_TTBR0]=NV_RAM+5*PAGE_SIZE;
	f->initial.sys[NATIVE_MAIR]=0xff;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_VBAR]=address(native_nested_vectors);
	f->initial.sys[NATIVE_ELR]=address(native_nested_probe);
	f->initial.sys[NATIVE_SPSR]=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	f->initial.sys[NATIVE_MPIDR]=UINT64_C(1)<<31;
	f->initial.x[0]=NV_RAM+2*PAGE_SIZE;
	f->initial.x[10]=UINT64_C(0x1020304050607080);
	f->initial.x[11]=UINT64_C(0x1122334455667788);
	return 0;
}

static void control_tests(nested_fixture*f){
	virt_exit exit={0};
	nested_host before={0},after={0};
	uintn_t flags=irq_save();
	host_bank(&before);
	int result=execute(f,native_nested_probe,VIRT_RUN_ARM64_NV_EL2,0,&exit);
	host_bank(&after);
	irq_restore(flags);
	check(!result&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[9]==8,"hardware NV makes physical EL1 report architectural EL2");
	check((f->actual.pstate&31)==ARM64_NATIVE_PSTATE_EL1H,"the physical state ABI remains EL1 after an NV exit");
	check(f->actual.q[8][0]==UINT64_C(0x5a5a5a5a5a5a5a5a),"NV execution retains the guest SIMD bank");
	check(!memcmp(&before,&after,sizeof(before))&&after.current_el==4,"the complete sampled host bank and EL2 controls are restored");
	const struct{
		const char*entry;
		unsigned op0,op1,crn,crm,op2,rt,direction;
	}controls[]={
		{native_nested_read_el2,3,4,1,0,0,10,1},
		{native_nested_write_el2,3,4,1,1,0,11,0},
		{native_nested_read_lower,3,0,12,0,0,10,1},
		{native_nested_read_stack,3,4,4,1,0,10,1},
		{native_nested_lower_sctlr,3,0,1,0,0,10,1},
		{native_nested_lower_ttbr,3,0,2,0,0,10,1},
		{native_nested_lower_tcr,3,0,2,0,2,10,1},
		{native_nested_lower_mair,3,0,10,2,0,10,1},
		{native_nested_translate,1,0,7,8,0,0,0},
		{native_nested_tlbi,1,4,8,3,0,31,0},
	};
	for(unsigned index=0;index<ARRAY_SIZE(controls);index++){
		result=execute(f,controls[index].entry,VIRT_RUN_ARM64_NV_EL2,0,&exit);
		uint64_t expected=(controls[index].op0<<20)|(controls[index].op1<<14)|(controls[index].crn<<10)|
			(controls[index].crm<<1)|(controls[index].op2<<17)|(controls[index].rt<<5)|controls[index].direction;
		bool valid=!result&&exit.reason==VIRT_EXIT_SYSREG&&((exit.arm64.esr>>26)&63)==NV_SYSREG_CLASS&&
			(exit.arm64.esr&UINT64_C(0x1ffffff))==expected&&f->actual.pc==address(controls[index].entry);
		if(!check(valid,"virtual controls and maintenance exit with their exact original PC and syndrome"))log_error(
			"NV control %u: errno %d exit %u PC 0x%llx ESR 0x%llx expected ISS 0x%llx",
			index,result,(unsigned)exit.reason,
			(unsigned long long)f->actual.pc,
			(unsigned long long)exit.arm64.esr,
			(unsigned long long)expected
		);
		check(f->actual.x[10]==f->initial.x[10]&&f->actual.x[11]==f->initial.x[11],"trapped register operands are not consumed or fabricated");
	}
	result=execute(f,native_nested_read_el2,VIRT_RUN_ARM64_NV_EL2,0,&exit);
	if(check(!result&&exit.reason==VIRT_EXIT_SYSREG,"return a virtual register read to its owning client")){
		uint64_t emulated=UINT64_C(0x454c32434f4e5458);
		f->actual.x[10]=emulated;
		f->actual.pc+=sizeof(uint32_t);
		check(!virt_vcpu_set_state(f->vcpu,&f->actual,sizeof(f->actual)),"the client publishes its own virtual register result");
		result=run(f,VIRT_RUN_ARM64_NV_EL2,&exit);
		check(!result&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[10]==emulated,"real guest execution resumes after client emulation");
	}
	result=execute(f,native_nested_eret,VIRT_RUN_ARM64_NV_EL2,0,&exit);
	check(
		!result&&exit.reason==VIRT_EXIT_ERET&&((exit.arm64.esr>>26)&63)==NV_ERET_CLASS&&f->actual.pc==address(native_nested_eret),
		"ERET exits before changing the virtual exception level"
	);
	f->initial.x[0]=NV_RAM+NV_SIZE;
	result=execute(f,native_nested_load,VIRT_RUN_ARM64_NV_EL2,0,&exit);
	check(
		!result&&(exit.reason==VIRT_EXIT_MMIO||exit.reason==VIRT_EXIT_FAULT)&&((exit.arm64.esr>>26)&63)==NV_DATA_ABORT_LOWER,
		"NV never grants access to unowned Stage-2 backing"
	);
	f->initial.x[0]=NV_RAM+2*PAGE_SIZE;
	result=spin(f,VIRT_RUN_ARM64_NV_EL2,&exit);
	check(
		!result&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0,
		"the EL2 deadline preempts a virtual EL2 loop with every guest DAIF mask set"
	);
}

static void permission_tests(nested_fixture*f){
	uint64_t*leaf=mm_pinned_data(f->ram)+7*PAGE_SIZE;
	virt_memory_view*view=virt_vm_memory(f->vm);
	leaf[0]=NV_RAM|NV_PAGE|NV_UXN;
	if(!check(!virt_vm_rearm_memory(f->vm,view),"publish a shared root with the normal EL1 UXN bit set"))goto done;
	virt_exit exit={0};
	for(unsigned iteration=0;iteration<4;iteration++){
		unsigned policy=(iteration&1)?VIRT_RUN_ARM64_NV_EL2:0;
		int result=execute(f,native_nested_probe,policy,0,&exit);
		bool valid=!result&&exit.reason==VIRT_EXIT_HVC;
		if(policy)valid=valid&&f->actual.x[24]==NV_TEST_FAULT_MARKER&&f->actual.sys[NATIVE_FAR]==NV_RAM&&
			((f->actual.sys[NATIVE_ESR]>>26)&63)==NV_INSTRUCTION_ABORT_CURRENT;
		else valid=valid&&f->actual.x[9]==4&&f->actual.x[24]!=NV_TEST_FAULT_MARKER;
		check(valid,"the same root and VMID enforce bit54 under NV and normal EL1 without stale execute permission");
	}
	leaf[0]=NV_RAM|NV_PAGE;
	leaf[2]=(NV_RAM+2*PAGE_SIZE)|NV_PAGE|NV_USER;
	if(!check(!virt_vm_rearm_memory(f->vm,view),"publish an EL0-accessible data page for effective PAN tests"))goto done;
	uint64_t mmfr1;
	__asm__ volatile("mrs %0,id_aa64mmfr1_el1":"=r"(mmfr1));
	if((mmfr1>>20)&15)for(unsigned iteration=0;iteration<4;iteration++){
		unsigned policy=(iteration&1)?VIRT_RUN_ARM64_NV_EL2:0;
		int result=execute(f,native_nested_load,policy,NV_PAN,&exit);
		bool valid=!result&&exit.reason==VIRT_EXIT_HVC;
		if(policy)valid=valid&&f->actual.x[11]==UINT64_C(0x73636f7065644e56)&&f->actual.x[9]==8;
		else valid=valid&&f->actual.x[24]==NV_TEST_FAULT_MARKER&&f->actual.sys[NATIVE_FAR]==NV_RAM+2*PAGE_SIZE&&
			((f->actual.sys[NATIVE_ESR]>>26)&63)==NV_DATA_ABORT_CURRENT;
		check(valid,"NV ignores the user AP bit and effective PAN while ordinary EL1 retains PAN protection");
	}
	leaf[2]=(NV_RAM+2*PAGE_SIZE)|NV_PAGE;
	check(!virt_vm_rearm_memory(f->vm,view),"restore the original privileged data mapping");
done:
	virt_memory_view_unref(view);
}

typedef struct nested_worker{
	nested_fixture*fixture;
	unsigned policy,cpu;
	uint64_t value;
	bool fault_traps;
}nested_worker;

static int run_worker(void*argument){
	nested_worker*worker=argument;
	virt_exit exit={0};
	worker->cpu=cpu_get_current()->index;
	const char*entry=worker->fault_traps?native_nested_read_esr:native_nested_probe;
	int result=execute(worker->fixture,entry,worker->policy,0,&exit);
	worker->value=worker->fixture->actual.x[9];
	if(worker->fault_traps){
		worker->value=exit.arm64.esr;
		if(!result&&(exit.reason!=VIRT_EXIT_SYSREG||worker->fixture->actual.pc!=address(entry)))result=EIO;
	}else if(!result&&exit.reason!=VIRT_EXIT_HVC)result=EIO;
	return result;
}

static void migration_tests(nested_fixture*f){
	unsigned peer=0;
	for(unsigned id=1;id<ARRAY_SIZE(cpus_virt_map);id++)if(cpus_virt_map[id]&&cpus_virt_map[id]->status==CPU_RUNNING){
		peer=id;
		break;
	}
	for(unsigned iteration=0;iteration<8;iteration++){
		unsigned cpu=(iteration&1)?peer:0,policy=(iteration&2)?0:VIRT_RUN_ARM64_NV_EL2;
		nested_worker worker={.fixture=f,.policy=policy};
		task*child=task_create_kernel_ex("virt-nested",run_worker,&worker,TASK_PRIORITY_DEFAULT,false);
		if(!check(child!=NULL,"create a bounded virtual EL2 migration worker"))return;
		int result=task_bind_cpu(child,cpu);
		if(!result)result=task_start(child);
		if(result){
			task_free(child);
			check(false,"start the worker on its selected PE");
			return;
		}
		int status=-1;
		check(
			!task_join(child,&status)&&!status&&worker.cpu==cpu&&worker.value==(policy?8:4),
			"BSP and AP execute alternating policies without leaking virtual CurrentEL"
		);
	}
	log_debug("NV_EL2_EXECUTION_PASS: BSP0 AP%u",peer);
}

static void fault_bank_tests(nested_fixture*f,bool supported){
	virt_exit exit={0};
	check(
		virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,VIRT_RUN_ARM64_NV_FAULT_TRAPS,&exit)==EINVAL,
		"fault-bank traps require the virtual EL2 execution policy"
	);
	f->initial.sys[NATIVE_ESR]=NV_ACTIVE_ESR;
	f->initial.sys[NATIVE_FAR]=NV_ACTIVE_FAR;
	check(!virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial)),"install an independent active fault bank");
	if(!supported){
		nested_host before={0},after={0};
		uintn_t flags=irq_save();
		host_bank(&before);
		int result=virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,NV_FAULT_POLICY,&exit);
		host_bank(&after);
		irq_restore(flags);
		check(result==ENOTSUP,"unavailable FGT refuses fault-bank entry");
		check(!memcmp(&before,&after,sizeof(before)),"unsupported fault traps leave the host bank unchanged");
		check(
			!virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual))&&!memcmp(&f->actual,&f->initial,sizeof(f->initial)),
			"unsupported fault traps leave the complete guest unchanged"
		);
		log_debug("NV_FAULT_BANK_UNAVAILABLE: no supported FGT policy without an unrepresented EL3 grant");
		return;
	}
	const struct{
		const char*entry;
		unsigned op1,crn,crm,rt,direction;
	}controls[]={
		{native_nested_read_esr,0,5,2,10,1},
		{native_nested_write_esr,0,5,2,11,0},
		{native_nested_read_far,0,6,0,10,1},
		{native_nested_write_far,0,6,0,11,0},
		{native_nested_read_esr2,4,5,2,10,1},
		{native_nested_write_esr2,4,5,2,11,0},
		{native_nested_read_far2,4,6,0,10,1},
		{native_nested_write_far2,4,6,0,11,0},
	};
	for(unsigned index=0;index<ARRAY_SIZE(controls);index++){
		nested_host before={0},after={0};
		uintn_t flags=irq_save();
		host_bank(&before);
		int result=execute(f,controls[index].entry,NV_FAULT_POLICY,0,&exit);
		host_bank(&after);
		irq_restore(flags);
		uint64_t expected=(UINT64_C(3)<<20)|(controls[index].op1<<14)|(controls[index].crn<<10)|
			(controls[index].crm<<1)|(controls[index].rt<<5)|controls[index].direction;
		check(
			!result&&exit.reason==VIRT_EXIT_SYSREG&&((exit.arm64.esr>>26)&63)==NV_SYSREG_CLASS&&
			(exit.arm64.esr&UINT64_C(0x1ffffff))==expected&&f->actual.pc==address(controls[index].entry),
			"upper and lower fault accesses exit separately at the original PC with the exact syndrome"
		);
		check(
			f->actual.x[10]==f->initial.x[10]&&f->actual.x[11]==f->initial.x[11]&&
			f->actual.sys[NATIVE_ESR]==NV_ACTIVE_ESR&&f->actual.sys[NATIVE_FAR]==NV_ACTIVE_FAR,
			"traps preserve operands and the independent active virtual EL2 fault bank"
		);
		check(!memcmp(&before,&after,sizeof(before)),"fault-bank execution restores host controls and fault registers");
		if(result||exit.reason!=VIRT_EXIT_SYSREG)continue;
		uint64_t lower=UINT64_C(0x454c314641554c54);
		if(controls[index].direction)f->actual.x[10]=lower;
		else lower=f->actual.x[11];
		f->actual.pc+=sizeof(uint32_t);
		check(!virt_vcpu_set_state(f->vcpu,&f->actual,sizeof(f->actual)),"publish a client-owned fault-register emulation");
		result=run(f,NV_FAULT_POLICY,&exit);
		check(
			!result&&exit.reason==VIRT_EXIT_HVC&&f->actual.sys[NATIVE_ESR]==NV_ACTIVE_ESR&&
			f->actual.sys[NATIVE_FAR]==NV_ACTIVE_FAR&&(controls[index].direction?f->actual.x[10]:f->actual.x[11])==lower,
			"resume real guest execution without aliasing the client's emulated fault bank"
		);
	}
	for(unsigned index=0;index<2;index++){
		unsigned policy=index?VIRT_RUN_ARM64_NV_EL2:0;
		int result=execute(f,native_nested_read_esr,policy,0,&exit);
		if(policy)check(!result&&exit.reason==VIRT_EXIT_SYSREG,"NV translation controls retain their own lower fault-read traps");
		else check(!result&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[10]==NV_ACTIVE_ESR,"optional fault traps do not leak into ordinary EL1");
	}
	int result=spin(f,NV_FAULT_POLICY,&exit);
	check(!result&&exit.reason==VIRT_EXIT_TIMESLICE,"fault traps retain the masked-IRQ deadline");
	unsigned peer=0;
	for(unsigned id=1;id<ARRAY_SIZE(cpus_virt_map);id++)if(cpus_virt_map[id]&&cpus_virt_map[id]->status==CPU_RUNNING){
		peer=id;
		break;
	}
	for(unsigned iteration=0;iteration<4;iteration++){
		unsigned cpu=(iteration&1)?peer:0;
		nested_worker worker={.fixture=f,.policy=NV_FAULT_POLICY,.fault_traps=true};
		task*child=task_create_kernel_ex("virt-fault-bank",run_worker,&worker,TASK_PRIORITY_DEFAULT,false);
		if(!check(child!=NULL,"create a bounded fault-bank migration worker"))return;
		result=task_bind_cpu(child,cpu);
		if(!result)result=task_start(child);
		if(result){
			task_free(child);
			check(false,"start a fault-bank worker on the requested PE");
			return;
		}
		int status=-1;
		result=task_join(child,&status);
		check(!result&&!status&&worker.cpu==cpu&&((worker.value>>26)&63)==NV_SYSREG_CLASS,"fault traps follow a vCPU across BSP and AP entries");
	}
	log_debug("NV_FAULT_BANK_PASS: BSP0 AP%u",peer);
}

static void cache_operand_tests(nested_fixture*f){
	uint64_t*middle=mm_pinned_data(f->ram)+6*PAGE_SIZE;
	uint64_t*leaf=mm_pinned_data(f->ram)+7*PAGE_SIZE;
	uint64_t alias=NV_RAM+(UINT64_C(1)<<21),ipa=0;
	middle[(alias>>21)&511]=(NV_RAM+7*PAGE_SIZE)|3;
	leaf[2]|=NV_USER|(UINT64_C(1)<<53)|NV_UXN;
	virt_memory_view*view=virt_vm_memory(f->vm);
	if(!check(!virt_vm_rearm_memory(f->vm,view),"publish an active NV alias with both normal EL1 XN bits and user AP set"))goto done;
	arm64_native_state original=f->initial;
	f->initial.x[0]=alias+2*PAGE_SIZE;
	f->initial.sys[NATIVE_PAR]=UINT64_C(0x1234567890abcdef);
	check(
		!arm64_guest_virtual_ipa(&f->initial,view,f->initial.x[0],&ipa)&&ipa==NV_RAM+2*PAGE_SIZE&&
		f->initial.sys[NATIVE_PAR]==UINT64_C(0x1234567890abcdef),
		"effective EL1 READ resolves the active NV alias without changing PAR or imposing XN/user execute rules"
	);
	virt_exit exit={0};
	int result=execute(f,native_nested_cache,VIRT_RUN_ARM64_NV_EL2,NV_PAN,&exit);
	for(unsigned operation=0;operation<2;operation++){
		if(!check(
			!result&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nested_cache)+operation*sizeof(uint32_t),
			"real NV PoU data/instruction maintenance returns its unchanged active VA operand"
		))break;
		check(f->actual.x[0]==alias+2*PAGE_SIZE,"cache retirement never consumes or rewrites the caller's VA");
		f->actual.pc+=sizeof(uint32_t);
		check(!virt_vcpu_set_state(f->vcpu,&f->actual,sizeof(f->actual)),"resume after client-owned maintenance completion");
		result=run(f,VIRT_RUN_ARM64_NV_EL2,&exit);
	}
	check(
		!result&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[11]==UINT64_C(0x73636f7065644e56),
		"cached NV execution observes its owned alias after maintenance"
	);
	leaf[2]=(NV_RAM+NV_SIZE)|NV_PAGE;
	check(!virt_vm_rearm_memory(f->vm,view),"point only the guest S1 alias at unowned Stage2 backing");
	result=execute(f,native_nested_cache,VIRT_RUN_ARM64_NV_EL2,0,&exit);
	if(check(!result&&exit.reason==VIRT_EXIT_SYSREG,"unowned NV maintenance still returns its original instruction to the client")){
		f->actual.pc+=2*sizeof(uint32_t);
		check(!virt_vcpu_set_state(f->vcpu,&f->actual,sizeof(f->actual)),"skip the client's two maintenance operations before an actual denied read");
		result=run(f,VIRT_RUN_ARM64_NV_EL2,&exit);
		check(
			!result&&(exit.reason==VIRT_EXIT_MMIO||exit.reason==VIRT_EXIT_FAULT)&&((exit.arm64.esr>>26)&63)==NV_DATA_ABORT_LOWER,
			"NV operand retirement never creates ownership for an unowned cache target"
		);
	}
	f->initial=original;
	leaf[2]=(NV_RAM+2*PAGE_SIZE)|NV_PAGE;
	middle[(alias>>21)&511]=0;
	check(!virt_vm_rearm_memory(f->vm,view),"restore the original NV mapping after cache operand coverage");
done:
	virt_memory_view_unref(view);
}

static int nested_selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error;
	passed=failed=0;
	nested_fixture*f=zalloc(sizeof(*f));
	if(!f)return ENOMEM;
	if(!check(!setup(f),"create a real cached-S1 nested execution fixture"))goto done;
	bool supported=!!(info.features&VIRT_ENGINE_ARM64_NV_EL2);
	check(supported==arm64_native_has_nv_el2(),"provider capability requires the monitor policy and actual CPU NV control set");
	bool fault_traps=!!(info.features&VIRT_ENGINE_ARM64_NV_FAULT_TRAPS);
	check(fault_traps==arm64_native_has_nv_fault_traps(),"fault traps require monitor support, actual FGT and usable controls");
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,NV_UNKNOWN_FLAG,&exit)==EINVAL,"reject unknown run policies");
	check(
		virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_UNCHANGED_TRANSLATION_WRITES,&exit)==EINVAL,
		"virtual EL2 cannot bypass its control model through unchanged-write acceleration"
	);
	if(!supported){
		check(!virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial)),"install a complete guest before unsupported-policy validation");
		nested_host before={0},after={0};
		uintn_t flags=irq_save();
		host_bank(&before);
		int result=virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,VIRT_RUN_ARM64_NV_EL2,&exit);
		host_bank(&after);
		irq_restore(flags);
		check(result==ENOTSUP,"unsupported hardware refuses NV before entry");
		check(!memcmp(&before,&after,sizeof(before)),"unsupported NV leaves the host register bank intact");
		check(
			!virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual))&&!memcmp(&f->initial,&f->actual,sizeof(f->actual)),
			"unsupported NV preserves every guest register"
		);
		check(!execute(f,native_nested_probe,0,0,&exit)&&exit.reason==VIRT_EXIT_HVC&&f->actual.x[9]==4,"ordinary EL1 remains available after refusal");
		log_debug("NV_EL2_UNAVAILABLE: current environment has no supported software-trap NV control set");
		fault_bank_tests(f,fault_traps);
		goto done;
	}
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL0;
	check(!virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial)),"prepare an EL0 state for policy validation");
	check(virt_vcpu_run_flags(f->vcpu,NV_TEST_BUDGET_US,VIRT_RUN_ARM64_NV_EL2,&exit)==EINVAL,"the virtual EL2 policy rejects a physical EL0 entry");
	control_tests(f);
	permission_tests(f);
	migration_tests(f);
	fault_bank_tests(f,fault_traps);
	cache_operand_tests(f);
done:
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 virtual EL2 self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nested,"virt-nested","actual virtual EL2 traps, permissions and host restoration",nested_selftest,SELFTEST_ALLOW_ENOTSUP);

static int fault_guard_selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error;
	passed=failed=0;
	uint64_t pfr0;
	__asm__ volatile("mrs %0,id_aa64pfr0_el1":"=r"(pfr0));
	if(!((pfr0>>NV_PFR0_EL3_SHIFT)&15))return ENOTSUP;
	check(!(info.features&VIRT_ENGINE_ARM64_NV_FAULT_TRAPS),"an unrepresented EL3 grant cannot advertise fault-bank traps");
	nested_fixture*f=zalloc(sizeof(*f));
	if(!f)return ENOMEM;
	if(check(!setup(f),"create a real guest for the secure-control guard"))fault_bank_tests(f,false);
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 virtual EL2 fault guard self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_fault_guard,"virt-nv-fault-guard","EL3 permission guard before optional FGT access",fault_guard_selftest,SELFTEST_ALLOW_ENOTSUP);
