/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "native-vcpu-test"
#include<arch/arm64/asm.h>
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<arch/arm64/virt-cpu.h>
#include<arch/arm64/emulated-pmu.h>
#include<reference/esr.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/time/clockevent.h>
#include<errno.h>
#include<platform.h>
#include<stdlib.h>
#include<string.h>

#define TEST_CODE UINT64_C(0x10000000)
#define TEST_DATA (TEST_CODE+PAGE_SIZE)
#define TEST_RO (TEST_DATA+PAGE_SIZE)
#define TEST_HOLE UINT64_C(0x20000000)
#define TEST_BUDGET_US 10000
#define TEST_HVC_MASK UINT64_C(0xffff)
#define TEST_SCTLR UINT64_C(0x30d00800)

extern char native_fixture_start[],native_fixture_end[];
extern char native_fixture_basic[],native_fixture_resume[],native_fixture_load[];
extern char native_fixture_store[],native_fixture_fetch[],native_fixture_private_hvc[];
extern char native_fixture_sysreg[],native_fixture_wfx[],native_fixture_smc[];
extern char native_fixture_loop[],native_fixture_counter[];
extern char native_fixture_pmccntr_el0[];
extern char native_fixture_mmu[];
extern char native_fixture_cache_loop[];
extern char native_fixture_tlbi_loop[];
extern int native_host_abi_run(arm64_native_vcpu*vcpu,unsigned budget_us,arm64_native_exit*exit);

static unsigned passed,failed;

typedef struct native_fixture{
	mm_pinned_region*ram;
	arm64_native_vm*vm;
	arm64_native_vcpu*vcpu;
	arm64_native_state state;
}native_fixture;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void destroy_fixture(native_fixture*fixture){
	arm64_native_vcpu_unref(fixture->vcpu);
	arm64_native_vm_unref(fixture->vm);
	mm_pinned_unref(fixture->ram);
	memzero(fixture,sizeof(*fixture));
}

static int create_fixture(native_fixture*fixture){
	virt_memory*memory=NULL;
	virt_memory_view*view=NULL;
	int result=ENOMEM;
	if(!(fixture->ram=mm_pinned_alloc(2))||!(memory=virt_memory_create(32)))goto done;
	size_t length=native_fixture_end-native_fixture_start;
	if(length>PAGE_SIZE){
		result=E2BIG;
		goto done;
	}
	memcpy(mm_pinned_data(fixture->ram),native_fixture_start,length);
	const unsigned access[]={VIRT_MEMORY_READ|VIRT_MEMORY_EXECUTE,VIRT_MEMORY_READ|VIRT_MEMORY_WRITE,VIRT_MEMORY_READ};
	for(unsigned id=0;id<ARRAY_SIZE(access);id++){
		virt_memory_slot slot={
			.address=TEST_CODE+id*PAGE_SIZE,
			.size=PAGE_SIZE,
			.offset=id*PAGE_SIZE,
			.access=access[id],
			.backing=fixture->ram,
		};
		if((result=virt_memory_set_slot(memory,id,&slot)))goto done;
	}
	view=virt_memory_acquire(memory);
	if(!(fixture->vm=arm64_native_vm_create(view))||!(fixture->vcpu=arm64_native_vcpu_create(fixture->vm,0))){
		result=errno?:ENOMEM;
		goto done;
	}
	result=0;
done:
	virt_memory_view_unref(view);
	virt_memory_unref(memory);
	if(result)destroy_fixture(fixture);
	return result;
}

static int reset_fixture(native_fixture*fixture,char*entry){
	memzero(&fixture->state,sizeof(fixture->state));
	fixture->state.pc=TEST_CODE+(entry-native_fixture_start);
	fixture->state.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	fixture->state.sp_el0=TEST_DATA+PAGE_SIZE-32;
	fixture->state.sp_el1=TEST_DATA+PAGE_SIZE;
	fixture->state.sys[NATIVE_SCTLR]=TEST_SCTLR;
	fixture->state.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	fixture->state.x[0]=TEST_DATA;
	return arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state);
}

static int run_guest(arm64_native_vcpu*vcpu,arm64_native_exit*exit){
	/* A pending host device IRQ may beat a short guest to its intended exit.
	 * Return through the host dispatcher before trying again. */
	for(unsigned attempt=0;attempt<64;attempt++){
		int result=native_host_abi_run(vcpu,TEST_BUDGET_US,exit);
		if(result||exit->reason!=NATIVE_EXIT_INTERRUPT)return result;
	}
	return ETIMEDOUT;
}

static bool run_for(native_fixture*fixture,arm64_native_exit_reason reason,arm64_native_exit*exit){
	/* TCG can be descheduled after arming the deadline but before ERET.
	 * A timer IRQ then validly returns an unconsumed guest instruction.
	 * Resume that saved state with a fixed retry bound; actual deadline
	 * tests still observe and assert the first TIMESLICE exit. */
	int result=ETIMEDOUT;
	for(unsigned attempt=0;attempt<64;attempt++){
		result=run_guest(fixture->vcpu,exit);
		if(result||exit->reason!=NATIVE_EXIT_TIMESLICE||reason==NATIVE_EXIT_TIMESLICE)break;
	}
	if(result||exit->reason!=reason){
		log_error(
			"guest result %d exit %u expected %u ESR 0x%llx FAR 0x%llx",result,exit->reason,reason,
			(unsigned long long)exit->esr,(unsigned long long)exit->far
		);
		return false;
	}
	return !arm64_native_vcpu_get_state(fixture->vcpu,&fixture->state);
}

static void basic_tests(native_fixture*fixture){
	arm64_native_exit exit={0};
	check(!reset_fixture(fixture,native_fixture_basic),"initialize EL1h guest state");
	fixture->state.x[2]=19;
	fixture->state.x[3]=23;
	fixture->state.sys[NATIVE_CONTEXTIDR]=42;
	check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state),"supply guest GPR operands");
	uint64_t before[4],after[4];
	uint64_t timer_before[5],timer_after[5];
	bool mask_before=true,mask_after=false;
	clockevent_device*event=clockevent_get_current();
	uintn_t flags=irq_save();
	bool timer_mask=event&&!irq_get_irqchip_state(event->irq,IRQCHIP_STATE_MASKED,&mask_before);
	__asm__ volatile(
		"mrs %0,cntp_ctl_el0; mrs %1,cntp_cval_el0; mrs %2,cntv_ctl_el0; mrs %3,cntv_cval_el0; mrs %4,cntfrq_el0"
		:"=r"(timer_before[0]),"=r"(timer_before[1]),"=r"(timer_before[2]),"=r"(timer_before[3]),"=r"(timer_before[4])
	);
	__asm__ volatile("mrs %0,sctlr_el1; mrs %1,ttbr1_el1; mrs %2,tpidr_el1; mrs %3,tcr_el1"
		:"=r"(before[0]),"=r"(before[1]),"=r"(before[2]),"=r"(before[3]));
	bool ran=run_for(fixture,NATIVE_EXIT_HVC,&exit);
	__asm__ volatile("mrs %0,sctlr_el1; mrs %1,ttbr1_el1; mrs %2,tpidr_el1; mrs %3,tcr_el1"
		:"=r"(after[0]),"=r"(after[1]),"=r"(after[2]),"=r"(after[3]));
	__asm__ volatile(
		"mrs %0,cntp_ctl_el0; mrs %1,cntp_cval_el0; mrs %2,cntv_ctl_el0; mrs %3,cntv_cval_el0; mrs %4,cntfrq_el0"
		:"=r"(timer_after[0]),"=r"(timer_after[1]),"=r"(timer_after[2]),"=r"(timer_after[3]),"=r"(timer_after[4])
	);
	if(timer_mask)timer_mask=!irq_get_irqchip_state(event->irq,IRQCHIP_STATE_MASKED,&mask_after);
	irq_restore(flags);
	if(!check(ran,"real EL1 guest returns through HVC"))return;
	check(!memcmp(before,after,sizeof(before)),"host MMU and per-CPU TLS survive guest register changes");
	check(timer_mask&&mask_before==mask_after,"native entry restores this CPU's actual clockevent PPI mask");
	check(
		(timer_before[0]&3)==(timer_after[0]&3)&&timer_before[1]==timer_after[1]&&
		(timer_before[2]&3)==(timer_after[2]&3)&&timer_before[3]==timer_after[3]&&timer_before[4]==timer_after[4],
		"host physical/virtual timer controls, deadlines and frequency survive guest execution"
	);
	uint64_t*data=(void*)((uint8_t*)mm_pinned_data(fixture->ram)+PAGE_SIZE);
	check(data[0]==4,"CurrentEL proves the fixture executed at EL1");
	check(data[1]==42&&fixture->state.x[12]==19&&fixture->state.x[13]==23,"guest arithmetic and real stack access use authorized RAM");
	check(data[2]==UINT64_C(0xa5a5a5a5a5a5a5a5)&&data[4]==UINT64_C(0x5a5a5a5a5a5a5a5a),"guest FPSIMD executes and stores vector data");
	check(fixture->state.q[0][0]==data[2]&&fixture->state.q[8][1]==data[4],"exit captures guest SIMD state");
	check(
		fixture->state.sys[NATIVE_TPIDR0]==42&&fixture->state.sys[NATIVE_TPIDRRO]==42&&
		fixture->state.sys[NATIVE_TPIDR1]==42&&fixture->state.sys[NATIVE_CONTEXTIDR]==42,
		"guest TLS and context ID are banked independently of the host"
	);
	check((exit.esr&TEST_HVC_MASK)==0x1234,"HVC immediate is reported to the owner");
	check(fixture->state.pc==TEST_CODE+(native_fixture_resume-native_fixture_start),"HVC captures the architecturally advanced return PC");
	check(run_for(fixture,NATIVE_EXIT_HVC,&exit)&&fixture->state.x[11]==43,"reentry resumes saved GPRs and PC");
	bool repeated=true;
	for(unsigned i=0;i<16;i++)if(!run_for(fixture,NATIVE_EXIT_HVC,&exit)||fixture->state.x[11]!=44+i)repeated=false;
	check(repeated,"repeated entries retain guest state and restore the host each time");
}

static void timer_entry_tests(native_fixture*fixture){
	for(unsigned timer=0;timer<2;timer++){
		check(!reset_fixture(fixture,native_fixture_basic),"reset a native timer-entry fixture");
		unsigned ctl=timer?NATIVE_CNTP_CTL:NATIVE_CNTV_CTL;
		fixture->state.sys[ctl]=1;
		check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state),"arm an already expired architected timer");
		arm64_native_exit exit={0};
		int result=arm64_native_vcpu_run(fixture->vcpu,1000,&exit);
		check(!result&&exit.reason==NATIVE_EXIT_INTERRUPT,"native timer transition returns before entering the guest");
		check(!arm64_native_vcpu_get_state(fixture->vcpu,&fixture->state),"read the untouched guest state");
		check(fixture->state.pc==TEST_CODE+(native_fixture_basic-native_fixture_start),"pre-entry timer exit cannot execute a guest instruction");
		fixture->state.sys[ctl]=0;
		check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state),"disable the pending native timer");
		check(run_for(fixture,NATIVE_EXIT_HVC,&exit),"guest resumes after reporting the deasserted timer level");
	}
}

static void pmu_tests(native_fixture *fixture)
{
	uint64_t before, after;
	uint16_t reg;
	arm64_native_exit exit={0};
	bool trapped;

	__asm__ volatile("mrs %0,pmuserenr_el0":"=r"(before));
	check(!reset_fixture(fixture,native_fixture_pmccntr_el0),"initialize an EL0 PMU probe");
	fixture->state.pstate=ARM64_NATIVE_PSTATE_EL0;
	check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state),
		"enter the PMU probe at EL0");
	trapped=run_for(fixture,NATIVE_EXIT_SYSREG,&exit);
	__asm__ volatile("mrs %0,pmuserenr_el0":"=r"(after));
	reg=ARM64_CPU_SYSREG((exit.esr >> 20) & 3, (exit.esr >> 14) & 7,
		(exit.esr >> 10) & 15, (exit.esr >> 1) & 15, (exit.esr >> 17) & 7);
	check(trapped && ((exit.esr >> 26) & 63) == ESR_EC_TRAP_SYS_REG_INS &&
		(exit.esr & 1) && reg == ARM64_CPU_SYSREG(3,3,9,13,0),
		"EL0 PMCCNTR reaches the EL2 PMU trap instead of an undefined exception");
	check(before == after, "guest entry restores host PMU user access");
}

static void fault_test(native_fixture*fixture,char*entry,uint64_t target,arm64_native_exit_reason reason,const char*description){
	arm64_native_exit exit={0};
	if(reset_fixture(fixture,entry)){
		check(false,description);
		return;
	}
	fixture->state.x[1]=target;
	fixture->state.x[2]=UINT64_C(0xdeadbeef);
	check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state)&&run_for(fixture,reason,&exit),description);
}

static void isolation_tests(native_fixture*fixture){
	fault_test(fixture,native_fixture_load,TEST_HOLE,NATIVE_EXIT_MMIO,"unmapped guest IPA produces a Stage-2 MMIO exit");
	fault_test(fixture,native_fixture_store,TEST_RO,NATIVE_EXIT_FAULT,"Stage-2 denies writing read-only guest RAM");
	fault_test(fixture,native_fixture_store,TEST_CODE,NATIVE_EXIT_FAULT,"guest executable code is not writable");
	fault_test(fixture,native_fixture_fetch,TEST_DATA,NATIVE_EXIT_FAULT,"guest writable data is execute-never");
	fault_test(
		fixture,native_fixture_load,mm_virt_to_phys((uintn_t)basic_tests),NATIVE_EXIT_MMIO,
		"guest cannot read host kernel code at its real PA"
	);
	fault_test(
		fixture,native_fixture_store,mm_virt_to_phys((uintn_t)&passed),NATIVE_EXIT_MMIO,
		"guest cannot write host kernel data at its real PA"
	);
	fault_test(fixture,native_fixture_load,mm_pinned_phys(fixture->ram),NATIVE_EXIT_MMIO,"guest RAM backing PA is not an identity alias");
	const hyp_call_id calls[]={HYP_CALL_JUMP,HYP_CALL_JUMP_LIGHT,HYP_CALL_SCOPED,HYP_CALL_VCPU_RUN,HYP_CALL_TIMER_ACK};
	for(unsigned i=0;i<ARRAY_SIZE(calls);i++){
		arm64_native_exit exit={0};
		check(!reset_fixture(fixture,native_fixture_private_hvc),"reset private-HVC forgery fixture");
		fixture->state.x[0]=calls[i];
		fixture->state.x[1]=mm_virt_to_phys((uintn_t)basic_tests);
		check(
			!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state)&&run_for(fixture,NATIVE_EXIT_HVC,&exit)&&
			(exit.esr&TEST_HVC_MASK)==HYP_HVC_IMM&&fixture->state.x[0]==calls[i],
			"guest private HVC cannot invoke host monitor services"
		);
	}
	fault_test(fixture,native_fixture_sysreg,0,NATIVE_EXIT_SYSREG,"guest CPU ID access traps for explicit virtualization");
	fault_test(fixture,native_fixture_mmu,TEST_SCTLR,NATIVE_EXIT_SYSREG,"guest MMU configuration is intercepted before changing physical controls");
	fault_test(fixture,native_fixture_smc,0,NATIVE_EXIT_SMC,"guest firmware SMC is returned to the VM owner");
	arm64_native_exit exit={0};
	check(!reset_fixture(fixture,native_fixture_wfx)&&run_for(fixture,NATIVE_EXIT_WFI,&exit),"WFI yields instead of halting a host PE");
	int result=run_guest(fixture->vcpu,&exit);
	check(!result&&(exit.reason==NATIVE_EXIT_WFE||exit.reason==NATIVE_EXIT_HVC),"WFE traps or completes an already-pending event");
	if(!result&&exit.reason==NATIVE_EXIT_WFE)result=run_guest(fixture->vcpu,&exit);
	check(!result&&exit.reason==NATIVE_EXIT_HVC&&(exit.esr&TEST_HVC_MASK)==0x4567,"WFI/WFE resume beyond each completed instruction");
}

static void deadline_tests(native_fixture*fixture){
	arm64_native_exit exit={0};
	check(!reset_fixture(fixture,native_fixture_loop),"initialize interrupt-masked infinite guest");
	check(run_for(fixture,NATIVE_EXIT_TIMESLICE,&exit),"EL2 physical timer preempts a guest with all DAIF masks set");
	check(run_for(fixture,NATIVE_EXIT_TIMESLICE,&exit),"a second deadline works after restoring the host timer");
	arm64_native_vcpu_stop(fixture->vcpu);
	check(!arm64_native_vcpu_run(fixture->vcpu,TEST_BUDGET_US,&exit)&&exit.reason==NATIVE_EXIT_CANCELLED,"stopped vCPU does not enter its guest");
	check(!reset_fixture(fixture,native_fixture_counter)&&run_for(fixture,NATIVE_EXIT_HVC,&exit),"setting state explicitly restarts a stopped vCPU");
	check(arm64_native_vcpu_run(fixture->vcpu,0,&exit)==EINVAL,"zero execution budget is rejected");
	check(arm64_native_vcpu_run(fixture->vcpu,TEST_BUDGET_US+1,&exit)==EINVAL,"excessive execution budget is rejected");
	fixture->state.pstate=9;
	check(arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state)==EINVAL,"guest state cannot request an EL2 return");
	fixture->state.pstate=ARM64_NATIVE_PSTATE_EL1H;
	fixture->state.pc|=1;
	check(arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state)==EINVAL,"misaligned guest PC is rejected");
}

static void maintenance_deadline_tests(native_fixture*fixture){
	check(!reset_fixture(fixture,native_fixture_cache_loop),"reset the uncached maintenance loop");
	for(unsigned attempt=0;attempt<2;attempt++){
		arm64_native_exit exit={0};
		uint64_t start=timer_read_milliseconds();
		int result=run_guest(fixture->vcpu,&exit);
		uint64_t elapsed=timer_read_milliseconds()-start;
		/* The deadline can expire while taking either the PPI or a final
		 * maintenance trap; both must leave the loop and restore the host. */
		bool returned=exit.reason==NATIVE_EXIT_TIMESLICE||exit.reason==NATIVE_EXIT_SYSREG;
		check(!result&&returned&&elapsed>=TEST_BUDGET_US/1000,
				"uncached maintenance preserves its bounded execution deadline");
	}
}

static void tlbi_deadline_tests(native_fixture*fixture){
	if(!check(!reset_fixture(fixture,native_fixture_tlbi_loop),"initialize the masked-DAIF translation-maintenance loop"))return;
	fixture->state.x[1]=UINT64_C(0x1234567812345678);
	fixture->state.x[2]=UINT64_C(0xabcdef0123456789);
	if(!check(!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state),"retain real TLBI scratch-register operands"))return;
	for(unsigned repeat=0;repeat<2;repeat++){
		bool bounded=false;
		selftest_wait_loop("native vCPU returns its timeslice after transient host IRQ exits"){
			arm64_native_exit exit={0};
			uint64_t start=timer_read_milliseconds();
			int result=native_host_abi_run(fixture->vcpu,TEST_BUDGET_US,&exit);
			uint64_t elapsed=timer_read_milliseconds()-start;
			if(result)break;
			/* Ordinary host IRQs may interrupt a run early. A completed TLBI
			 * must continue in EL2 until that run's original deadline instead. */
			if(exit.reason==NATIVE_EXIT_INTERRUPT&&(exit.vector&AARCH64_EXC_TYPE_MASK)!=AARCH64_EXC_TYPE_SYNC)continue;
			bool returned=exit.reason==NATIVE_EXIT_TIMESLICE||exit.reason==NATIVE_EXIT_INTERRUPT;
				bounded=returned&&elapsed>=TEST_BUDGET_US/1000;
			break;
		}
		check(bounded,"TLBI loops retain their independent bounded deadline without per-instruction host returns");
	}
	check(!arm64_native_vcpu_get_state(fixture->vcpu,&fixture->state),"read the native state after repeated TLBI deadlines");
	check(
		fixture->state.x[0]==TEST_DATA&&fixture->state.x[1]==UINT64_C(0x1234567812345678)&&
		fixture->state.x[2]==UINT64_C(0xabcdef0123456789),
		"in-monitor TLBI preserves every guest scratch operand"
	);
}

typedef struct native_worker{
	arm64_native_vcpu*vcpu;
	unsigned*ready;
	uint64_t cpu;
}native_worker;

static int run_worker(void*argument){
	native_worker*worker=argument;
	__atomic_add_fetch(worker->ready,1,__ATOMIC_RELEASE);
	selftest_wait_while(__atomic_load_n(worker->ready,__ATOMIC_ACQUIRE)<2){
		task_yield();
	}
	uintn_t flags=irq_save();
	worker->cpu=cpu_get_current()->index;
	arm64_native_state state;
	arm64_native_exit exit={0};
	int result=0;
	for(unsigned i=0;i<32;i++){
		if((result=run_guest(worker->vcpu,&exit)))break;
		if(exit.reason!=NATIVE_EXIT_HVC||(result=arm64_native_vcpu_get_state(worker->vcpu,&state))||state.x[19]!=i+1){
			result=EIO;
			break;
		}
	}
	irq_restore(flags);
	return result;
}

static void concurrent_tests(native_fixture*fixture){
	unsigned online=0,ready=0,cpus[2];
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map)&&online<2;i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)cpus[online++]=i;
	if(online<2)return;
	arm64_native_vcpu*other=arm64_native_vcpu_create(fixture->vm,1);
	if(!check(other!=NULL,"create a second vCPU sharing the VM Stage-2 root"))return;
	check(!reset_fixture(fixture,native_fixture_counter),"initialize simultaneous vCPU counters");
	check(!arm64_native_vcpu_set_state(other,&fixture->state),"initialize the independent second vCPU bank");
	native_worker workers[2]={{.vcpu=fixture->vcpu,.ready=&ready},{.vcpu=other,.ready=&ready}};
	task*children[2]={0};
	for(unsigned i=0;i<ARRAY_SIZE(children);i++){
		children[i]=task_create_kernel_ex("native-vcpu",run_worker,&workers[i],TASK_PRIORITY_DEFAULT,false);
		if(children[i]&&(task_bind_cpu(children[i],cpus[i])||task_start(children[i])))task_free(children[i]),children[i]=NULL;
		check(children[i]!=NULL,"start an EL1 guest execution worker");
	}
	if(!children[0]||!children[1])__atomic_store_n(&ready,2,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)if(children[i]){
		int result=-1;
		check(!task_join(children[i],&result)&&!result,"parallel vCPUs finish with independent guest state");
	}
	if(children[0]&&children[1])check(workers[0].cpu!=workers[1].cpu,"concurrent guests really execute on distinct host PEs");
	arm64_native_vcpu_unref(other);
	check(!arm64_native_vcpu_create(fixture->vm,0)&&errno==EEXIST,"duplicate live vCPU ID is rejected");
}

static int native_selftest(void){
	hyp_info info;
	if(hyp_get_info(&info))return ENOTSUP;
	passed=failed=0;
	native_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	int result=create_fixture(fixture);
	if(check(!result,"create an owned VM, pinned guest memory and EL2 vCPU")){
		basic_tests(fixture);
		timer_entry_tests(fixture);
		if(arm64_emulated_pmu_host_present())pmu_tests(fixture);
		isolation_tests(fixture);
		deadline_tests(fixture);
		maintenance_deadline_tests(fixture);
		tlbi_deadline_tests(fixture);
		concurrent_tests(fixture);
	}
	mm_pinned_region*previous=mm_pinned_ref(fixture->ram);
	destroy_fixture(fixture);
	/* The lowest free VMID is reused with different physical backing. */
	for(unsigned i=0;!result&&i<8;i++){
		result=create_fixture(fixture);
		if(!check(!result,"recreate an independent VM with a recycled VMID"))break;
		check(mm_pinned_phys(previous)!=mm_pinned_phys(fixture->ram),"recycled VMID really uses different physical pages");
		arm64_native_exit exit={0};
		check(!reset_fixture(fixture,native_fixture_basic),"initialize new VMID backing");
		fixture->state.x[2]=100+i;
		fixture->state.x[3]=7;
		uint64_t*data=(void*)((uint8_t*)mm_pinned_data(fixture->ram)+PAGE_SIZE);
		check(
			!arm64_native_vcpu_set_state(fixture->vcpu,&fixture->state)&&run_for(fixture,NATIVE_EXIT_HVC,&exit)&&data[0]==4&&data[1]==107+i,
			"VMID recycling never resumes stale guest translations"
		);
		mm_pinned_unref(previous);
		previous=mm_pinned_ref(fixture->ram);
		destroy_fixture(fixture);
	}
	mm_pinned_unref(previous);
	free(fixture);
	log_info("ARM64 native vCPU self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(native_vcpu,"virt-native","owned EL1 vCPU execution and host isolation",native_selftest,SELFTEST_ALLOW_ENOTSUP);
