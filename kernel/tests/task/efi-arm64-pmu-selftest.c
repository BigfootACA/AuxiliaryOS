/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arm64-pmu-test"
#include"../../uefi/execution/execution-private.h"
#include<arch/arm64/emulated-pmu.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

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
	uint64_t old_tick=first.last_tick,old_count=first.cycle_count;
	check(arm64_emulated_pmu_write(&first,ARM64_EMULATED_PMINTENSET,30,ARM64_EMULATED_PMU_CYCLE_MASK)==ENOTSUP&&
		first.last_tick==old_tick&&first.cycle_count==old_count,"reject unimplemented IRQ delivery without mutating PMU state");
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

static int model_selftest(void){
	passed=failed=0;
	model_tests();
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
