/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arm64-pmu-test"
#include"../../uefi/execution/execution-private.h"
#include"../../virt/arm64/guest-machine-private.h"
#include<arch/arm64/emulated-pmu.h>
#include<kernel/tests/selftest.h>
#include<reference/esr.h>
#include<errno.h>
#include<string.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t read(arm64_emulated_pmu*pmu,arm64_emulated_pmu_register reg,uint64_t now){
	uint64_t value=UINT64_MAX;
	check(!arm64_emulated_pmu_read(pmu,reg,now,&value),"read a supported virtual PMU register");
	return value;
}

static void enable(arm64_emulated_pmu*pmu,uint64_t now){
	check(!arm64_emulated_pmu_write(pmu,ARM64_EMULATED_PMCR,now,ARM64_EMULATED_PMCR_ENABLE),"enable virtual cycle controls");
	check(!arm64_emulated_pmu_write(pmu,ARM64_EMULATED_PMCNTENSET,now,ARM64_EMULATED_PMU_CYCLE_MASK),"enable dedicated virtual cycle counter");
}

static void model_tests(void){
	arm64_emulated_pmu first,other;
	check(!arm64_emulated_pmu_init(&first,0,3,1),"initialize explicit source and virtual CPU frequencies");
	check(!arm64_emulated_pmu_init(&other,0,3,1),"initialize independent PMU state");
	enable(&first,0);
	check(read(&first,ARM64_EMULATED_PMCCNTR,1)==0,"retain fractional source cycles");
	check(read(&first,ARM64_EMULATED_PMCCNTR,2)==0,"short samples do not invent complete cycles");
	check(read(&first,ARM64_EMULATED_PMCCNTR,3)==1,"fractional samples accumulate without truncation loss");
	check(read(&other,ARM64_EMULATED_PMCCNTR,3)==0,"other CPU state remains disabled and independent");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCNTENCLR,3,ARM64_EMULATED_PMU_CYCLE_MASK),"stop through cycle-clear alias");
	check(read(&first,ARM64_EMULATED_PMCCNTR,6)==1,"disabled counter does not accumulate stopped time");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCNTENSET,6,UINT64_MAX),"ignore nonexistent event-counter enable bits");
	check(read(&first,ARM64_EMULATED_PMCNTENCLR,6)==ARM64_EMULATED_PMU_CYCLE_MASK,"set and clear aliases share only implemented enable bits");
	check(read(&first,ARM64_EMULATED_PMCCNTR,9)==2,"reenable resumes from the preserved value");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCCFILTR,9,ARM64_EMULATED_PMCCFILTR_EL1),"filter logical EL1 cycles");
	check(read(&first,ARM64_EMULATED_PMCCNTR,12)==2,"excluded EL1 does not count");
	check(!arm64_emulated_pmu_set_level(&first,12,ARM64_EMULATED_PMU_EL0),"change declared virtual execution level");
	check(read(&first,ARM64_EMULATED_PMCCNTR,15)==3,"EL1 exclusion does not exclude EL0");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCCFILTR,15,ARM64_EMULATED_PMCCFILTR_EL0),"filter logical EL0 cycles");
	check(read(&first,ARM64_EMULATED_PMCCNTR,18)==3,"excluded EL0 does not count");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMSELR,18,31),"select the architectural cycle-filter alias");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMXEVTYPER,18,0),"clear filter through PMXEVTYPER alias");
	check(read(&first,ARM64_EMULATED_PMCCFILTR,18)==0,"filter aliases share state");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCR,18,0),"stop all counters through PMCR");
	check(read(&first,ARM64_EMULATED_PMCCNTR,21)==3,"PMCR enable gate stops accumulation");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCCNTR,21,UINT64_MAX-1),"write all64 bits of cycle value");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCR,21,ARM64_EMULATED_PMCR_ENABLE),"resume near counter overflow");
	check(read(&first,ARM64_EMULATED_PMCCNTR,27)==0,"64-bit cycle counter wraps naturally");
	check(read(&first,ARM64_EMULATED_PMOVSCLR,27)==ARM64_EMULATED_PMU_CYCLE_MASK,"overflow latches the cycle status bit");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMCR,27,ARM64_EMULATED_PMCR_RESET_CYCLE),"reset the counter through command bit");
	check(read(&first,ARM64_EMULATED_PMCR,27)==ARM64_EMULATED_PMCR_LONG_CYCLE,"AArch64-only LC is RES1 and reset commands read zero");
	check(read(&first,ARM64_EMULATED_PMOVSSET,27)==ARM64_EMULATED_PMU_CYCLE_MASK,"cycle reset does not clear sticky overflow");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMOVSCLR,27,ARM64_EMULATED_PMU_CYCLE_MASK),"clear overflow using W1C");
	check(read(&first,ARM64_EMULATED_PMOVSSET,27)==0,"overflow clears only through status control");
	check(!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMINTENSET,30,ARM64_EMULATED_PMU_CYCLE_MASK)&&
		read(&first,ARM64_EMULATED_PMINTENSET,30)==ARM64_EMULATED_PMU_CYCLE_MASK&&
		!arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMINTENCLR,30,ARM64_EMULATED_PMU_CYCLE_MASK)&&
		read(&first,ARM64_EMULATED_PMINTENCLR,30)==0,"PMINTEN exposes only the implemented cycle mask");
	check(read(&first,ARM64_EMULATED_PMCEID0,27)==0&&read(&first,ARM64_EMULATED_PMCEID1,27)==0,"do not advertise programmable hardware events");
	check(!arm64_emulated_pmu_init(&first,0,UINT32_MAX,UINT32_MAX),"support maximum32-bit source and cycle frequencies");
	enable(&first,0);
	check(read(&first,ARM64_EMULATED_PMCCNTR,UINT64_MAX)==UINT64_MAX,"maximum ratios avoid intermediate overflow");
	check(read(&first,ARM64_EMULATED_PMCCNTR,0)==0&&read(&first,ARM64_EMULATED_PMOVSCLR,0)==ARM64_EMULATED_PMU_CYCLE_MASK,
		"source-clock wrap preserves a one-tick counter increment");
	check(!arm64_emulated_pmu_init(&first,0,1,UINT32_MAX),"initialize a large conversion interval");
	enable(&first,0);
	check(read(&first,ARM64_EMULATED_PMCCNTR,UINT64_MAX)==(uint64_t)(0-UINT64_C(0xffffffff))&&
		read(&first,ARM64_EMULATED_PMOVSSET,UINT64_MAX)==ARM64_EMULATED_PMU_CYCLE_MASK,"long samples preserve modular count and detect multiple wraps");
}

static void reset_guest_state(arm64_native_state*state,unsigned mode){
	memset(state,0,sizeof(*state));
	state->pc=UINT64_C(0x2000);
	state->pstate=mode;
	state->sys[NATIVE_VBAR]=UINT64_C(0x8000);
}

static bool undefined_at(const arm64_native_state*state,uint64_t pc,uint64_t vector){
	uint64_t esr=state->sys[NATIVE_ESR];
	return state->pc==vector&&state->sys[NATIVE_ELR]==pc&&
		((esr>>26)&63)==ESR_EC_UNKNOWN&&(esr&(UINT64_C(1)<<25))&&
		(state->pstate&31)==ARM64_NATIVE_PSTATE_EL1H;
}

static void trap_tests(void){
	const uint16_t pmccntr=ARM64_CPU_SYSREG(3,3,9,13,0);
	const uint16_t pmxevcntr=ARM64_CPU_SYSREG(3,3,9,13,2);
	const uint16_t pmevcntr0=ARM64_CPU_SYSREG(3,3,14,8,0);
	arm64_emulated_pmu pmu;
	arm64_native_state state;
	check(!arm64_emulated_pmu_init(&pmu,0,3,1),"initialize guest-visible PMU state");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	state.x[5]=UINT64_C(0xdeadbeef);
	check(!arm64_guest_pmu_access(&pmu,&state,pmccntr,5,false)&&
		undefined_at(&state,UINT64_C(0x2000),UINT64_C(0x8400))&&state.x[5]==UINT64_C(0xdeadbeef),
		"EL0 PMU access with EN clear injects undefined at the guest vector");
	pmu.user_access=ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_CR;
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_pmu_access(&pmu,&state,pmccntr,5,false)&&state.pc==UINT64_C(0x2004),
		"enabled EL0 cycle counter access is emulated without an exception");
	pmu.user_access=ARM64_EMULATED_PMU_USERENR_EN|ARM64_EMULATED_PMU_USERENR_ER;
	pmu.selected=0;
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_pmu_access(&pmu,&state,pmxevcntr,5,false)&&
		undefined_at(&state,UINT64_C(0x2000),UINT64_C(0x8400)),
		"an unavailable selected event counter injects undefined");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL1H);
	check(!arm64_guest_pmu_access(&pmu,&state,pmevcntr0,5,false)&&
		undefined_at(&state,UINT64_C(0x2000),UINT64_C(0x8200)),
		"an unsupported programmable counter injects undefined instead of a host error");
	arm64_emulated_pmu_init(&pmu,0,3,1);
	pmu.available=false;
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_pmu_access(&pmu,&state,pmccntr,5,false)&&
		undefined_at(&state,UINT64_C(0x2000),UINT64_C(0x8400)),
		"a guest PMU access becomes undefined when the host has no PMU");
	pmu.available=true;
	check(!arm64_emulated_pmu_write(&pmu,ARM64_EMULATED_PMCR,0,
		ARM64_EMULATED_PMCR_ENABLE|ARM64_EMULATED_PMCR_DIVIDE|
		ARM64_EMULATED_PMCR_EXPORT|ARM64_EMULATED_PMCR_RESET_EVENTS|
		ARM64_EMULATED_PMCR_RESET_CYCLE)&&
		read(&pmu,ARM64_EMULATED_PMCR,0)==
		(ARM64_EMULATED_PMCR_ENABLE|ARM64_EMULATED_PMCR_DIVIDE|
		 ARM64_EMULATED_PMCR_EXPORT|ARM64_EMULATED_PMCR_LONG_CYCLE),
		"PMCR preserves writable controls, N stays zero, and C/P read as commands");
}

static uint64_t guest_sysreg_esr(uint16_t reg,bool write,unsigned rt){
	return ((uint64_t)ESR_EC_TRAP_SYS_REG_INS<<26)|(UINT64_C(1)<<25)|
		((uint64_t)((reg>>14)&3)<<20)|((uint64_t)((reg>>11)&7)<<14)|
		((uint64_t)((reg>>7)&15)<<10)|((uint64_t)((reg>>3)&15)<<1)|
		((uint64_t)(reg&7)<<17)|((uint64_t)rt<<5)|(write?0:1);
}

static void machine_access_tests(void){
	arm64_guest_cpu*model=arm64_guest_cpu_create(32,false);
	arm64_guest_machine machine={0};
	arm64_native_state state;
	arm64_emulated_pmu pmu;
	if(!check(model!=NULL,"create a guest CPU model for timer/PMU dispatch"))return;
	check(!arm64_emulated_pmu_init(&pmu,0,3,1),"initialize the guest PMU for dispatch tests");
	pmu.available=true;
	machine.model=model;
	machine.pmu=pmu;
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,0,1),false,5))&&state.pc==UINT64_C(0x2004)&&
		state.sys[NATIVE_ESR]==0,"guest CNTPCT_EL0 read reaches the generic timer path");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,0,2),false,5))&&state.pc==UINT64_C(0x2004)&&
		state.sys[NATIVE_ESR]==0,"guest CNTVCT_EL0 read reaches the generic timer path");
	uint64_t before=virt_guest_counter();
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,0,5),false,5))&&state.pc==UINT64_C(0x2004)&&
		state.x[5]>=before&&state.x[5]<=virt_guest_counter(),
		"guest CNTPCTSS_EL0 read returns the physical counter");
	before=virt_guest_counter();
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,0,6),false,5))&&state.pc==UINT64_C(0x2004)&&
		state.x[5]>=before&&state.x[5]<=virt_guest_counter(),
		"guest CNTVCTSS_EL0 read returns the virtual counter");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	state.x[5]=1;
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,2,1),true,5))&&state.pc==UINT64_C(0x2004)&&
		state.sys[NATIVE_CNTP_CTL]==1,"guest CNTP_CTL_EL0 write arms the generic timer path");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
	state.x[5]=UINT64_C(0xdeadbeef);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,3,14,1,0),false,5))&&
		state.pc==UINT64_C(0x8400)&&((state.sys[NATIVE_ESR]>>26)&63)==ESR_EC_UNKNOWN&&
		state.x[5]==UINT64_C(0xdeadbeef),
		"unhandled CRn=14 timer encoding injects UNDEF and keeps the VM alive");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL1H);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,0,9,12,0),false,5))&&state.pc==UINT64_C(0x2004)&&
		state.x[5]!=0,"guest PMCR_EL1 read is emulated instead of tearing down the VM");
	reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL1H);
	check(!arm64_guest_machine_sysreg(&machine,&state,
		guest_sysreg_esr(ARM64_CPU_SYSREG(3,0,9,13,0),false,5))&&state.pc==UINT64_C(0x2004),
		"guest PMCCNTR_EL1 read is emulated instead of tearing down the VM");
	arm64_guest_cpu_destroy(model);
}

static int model_selftest(void){
	passed=failed=0;
	if(!arm64_emulated_pmu_host_present()){
		arm64_emulated_pmu pmu;
		arm64_native_state state;
		check(!arm64_emulated_pmu_init(&pmu,0,3,1)&&!pmu.available,
			"a host without PMUv3 advertises no virtual PMU");
		reset_guest_state(&state,ARM64_NATIVE_PSTATE_EL0);
		check(!arm64_guest_pmu_access(&pmu,&state,ARM64_CPU_SYSREG(3,3,9,13,0),5,false)&&
			undefined_at(&state,UINT64_C(0x2000),UINT64_C(0x8400)),
			"a no-PMU host delivers guest PMU access as undefined");
		log_info("ARM64 virtual PMU self test done: %u passed, %u failed",passed,failed);
		return failed?EIO:0;
	}
	model_tests();
	trap_tests();
	machine_access_tests();
	log_info("ARM64 virtual PMU self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void release(void*context){
	efi_domain_unref(context);
}

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native PMU Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare native PMU services"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-pmu-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"load actual PMU register instructions"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start native PMU fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		bool joined=!task_join(child,&code);
		if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"unimplemented PMU IRQ request faults only the Runtime");
		else check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"real PMU gate reset filter and overflow instructions complete");
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	if(fault)check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages,"PMU failure reclaims the complete Runtime");
	else check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"native PMU success leaves no hidden allocation"
	);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"destroy native PMU Runtime");
	efi_domain_unref(domain);
}

static int native_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/pmu-probe.efi",FILE_READ))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native("/efi/pmu-probe.efi",false);
	native("/efi/pmu-fault.efi",true);
	log_info("EFI ARM64 PMU self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_virtual_pmu,"arm64-virtual-pmu","virtual cycle clock and control semantics",model_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(efi_arm64_pmu,"efi-arm64-pmu","native isolated PMU register bridge",native_selftest,SELFTEST_ALLOW_ENODEV);
