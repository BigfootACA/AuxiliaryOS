/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "guest-services-test"
#include<kernel/virt/guest-services.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<linux/psci.h>
#include<arch/arm64/asm/kvm.h>
#include<errno.h>
#include<string.h>

#define TEST_CPUS 4

typedef struct fake_cpu{
	uint64_t mpidr;
	virt_guest_power power;
	bool present;
	bool waiting;
	uint64_t entry,context;
}fake_cpu;

typedef struct fake_vm{
	fake_cpu cpus[TEST_CPUS];
	unsigned on_events,off_events,suspend_events;
	bool reset_event,off_event;
}fake_vm;

static unsigned passed,failed;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static unsigned count(void*data){
	(void)data;
	return TEST_CPUS;
}

static int describe(void*data,unsigned id,uint64_t*mpidr,virt_guest_power*state){
	fake_vm*vm=data;
	if(id>=TEST_CPUS||!vm->cpus[id].present)return -ENOENT;
	*mpidr=vm->cpus[id].mpidr;
	*state=vm->cpus[id].power;
	return 0;
}

static int power_on(void*data,unsigned id,uint64_t entry,uint64_t context){
	fake_vm*vm=data;
	vm->cpus[id].entry=entry,vm->cpus[id].context=context;
	vm->cpus[id].power=VIRT_GUEST_POWER_ON;
	vm->on_events++;
	return 0;
}

static int power_off(void*data,unsigned id){
	fake_vm*vm=data;
	vm->cpus[id].power=VIRT_GUEST_POWER_OFF;
	vm->off_events++;
	return 0;
}

static int suspend(void*data,unsigned id){
	fake_vm*vm=data;
	vm->cpus[id].waiting=true;
	vm->suspend_events++;
	return 0;
}

static int system(void*data,bool reset){
	fake_vm*vm=data;
	if(reset)vm->reset_event=true;
	else vm->off_event=true;
	return 0;
}

static uint64_t call(fake_vm*vm,unsigned self,uint32_t function,bool legacy,
	uint64_t a1,uint64_t a2,uint64_t a3){
	virt_guest_psci_ops ops={
		.ctx=vm,.self=self,
		.count=count,.describe=describe,.power_on=power_on,
		.power_off=power_off,.suspend=suspend,.system=system,
	};
	uint64_t args[4]={function,a1,a2,a3};
	int r=virt_guest_psci_call(&ops,function,legacy,args);
	if(r)return UINT64_MAX;
	return args[0];
}

static void psci_test(void){
	fake_vm vm={
		.cpus={
			{.mpidr=0x0,.power=VIRT_GUEST_POWER_ON,.present=true},
			{.mpidr=0x1,.power=VIRT_GUEST_POWER_OFF,.present=true},
			{.mpidr=0x100,.power=VIRT_GUEST_POWER_OFF,.present=true},
			{.mpidr=0x101,.power=VIRT_GUEST_POWER_SUSPENDED,.present=true},
		},
	};
	check(call(&vm,0,PSCI_0_2_FN_PSCI_VERSION,false,0,0,0)==PSCI_VERSION(0,2),
		"VERSION reports PSCI 0.2");
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,1,0x40000000,0x1234)==PSCI_RET_SUCCESS,
		"CPU_ON starts a powered-off vCPU");
	check(vm.cpus[1].power==VIRT_GUEST_POWER_ON&&vm.cpus[1].entry==0x40000000&&
		vm.cpus[1].context==0x1234,"CPU_ON sets the entry point and context");
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,1,0x40000000,0)==PSCI_RET_ALREADY_ON,
		"CPU_ON of a running vCPU is ALREADY_ON");
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,0x42,0x40000000,0)==PSCI_RET_INVALID_PARAMS,
		"CPU_ON of an unknown affinity is invalid");
	vm.cpus[2].power=VIRT_GUEST_POWER_OFF;
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,0x100,0x40000002,0)==PSCI_RET_INVALID_ADDRESS,
		"CPU_ON of a misaligned entry is invalid");
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x1,0,0)==PSCI_0_2_AFFINITY_LEVEL_ON,
		"affinity level 0 reports the vCPU");
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x100,1,0)==PSCI_0_2_AFFINITY_LEVEL_ON,
		"affinity level 1 reports the present cluster");
	/* Cluster 0 holds vCPU 0 (on) and vCPU 1 (on after CPU_ON); a CPU that is
	 * off inside an otherwise running cluster must not mask the cluster ON. */
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x0,1,0)==PSCI_0_2_AFFINITY_LEVEL_ON,
		"a cluster is ON when any of its vCPUs is on");
	vm.cpus[1].power=VIRT_GUEST_POWER_OFF;
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x1,1,0)==PSCI_0_2_AFFINITY_LEVEL_ON,
		"one on vCPU keeps its cluster ON");
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x0,0,0)==PSCI_0_2_AFFINITY_LEVEL_ON,
		"level 0 answers for the named vCPU alone");
	vm.cpus[0].power=VIRT_GUEST_POWER_OFF;
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x1,1,0)==PSCI_0_2_AFFINITY_LEVEL_OFF,
		"a cluster with every vCPU off is OFF");
	vm.cpus[0].power=VIRT_GUEST_POWER_ON;
	check(call(&vm,0,PSCI_0_2_FN_CPU_OFF,false,0,0,0)==PSCI_RET_SUCCESS&&
		vm.cpus[0].power==VIRT_GUEST_POWER_OFF,"CPU_OFF stops the caller");
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x200,1,0)==PSCI_RET_INVALID_PARAMS,
		"affinity level 1 of an absent cluster is invalid");
	vm.cpus[3].present=false;
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x101,0,0)==PSCI_RET_INVALID_PARAMS,
		"an absent vCPU slot does not answer affinity");
	vm.cpus[3].present=true;
	check(call(&vm,0,PSCI_0_2_FN64_AFFINITY_INFO,false,0x0,4,0)==PSCI_RET_INVALID_PARAMS,
		"an affinity level beyond 3 is invalid");
	check(call(&vm,0,PSCI_0_2_FN_MIGRATE_INFO_TYPE,false,0,0,0)==PSCI_0_2_TOS_MP,
		"MIGRATE_INFO_TYPE reports no migration");
	check(call(&vm,0,PSCI_0_2_FN64_CPU_SUSPEND,false,1,0,0)==PSCI_RET_SUCCESS&&
		vm.suspend_events==1,"CPU_SUSPEND enters standby");
	check(call(&vm,0,0xdeadbeef,false,0,0,0)==PSCI_RET_NOT_SUPPORTED,
		"an unknown function is not supported");
	check(call(&vm,0,PSCI_0_2_FN_SYSTEM_OFF,false,0,0,0)==PSCI_RET_INTERNAL_FAILURE&&
		vm.off_event,"SYSTEM_OFF reports the event");
	check(call(&vm,0,PSCI_0_2_FN_SYSTEM_RESET,false,0,0,0)==PSCI_RET_INTERNAL_FAILURE&&
		vm.reset_event,"SYSTEM_RESET reports the event");
	vm.cpus[3].power=VIRT_GUEST_POWER_OFF;
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,0x8000000000000000ULL,0x40000000,0)==
		PSCI_RET_INVALID_PARAMS,"reserved affinity bits are refused");
	vm.cpus[2].power=VIRT_GUEST_POWER_ON;
	check(call(&vm,0,PSCI_0_2_FN64_CPU_ON,false,0x100,0x40000000,0)==PSCI_RET_ALREADY_ON,
		"the 64-bit function number finds an already running vCPU");
	check(call(&vm,0,PSCI_0_2_FN_CPU_ON,false,0x101,0x1234567880000000ULL,0)==PSCI_RET_SUCCESS&&
		vm.cpus[3].entry==0x80000000ULL,"a 32-bit call truncates its arguments");
	check(call(&vm,0,KVM_PSCI_FN_CPU_OFF,true,0,0,0)==PSCI_RET_SUCCESS&&vm.off_events==2,
		"legacy CPU_OFF stops the caller");
	vm.cpus[0].power=VIRT_GUEST_POWER_OFF;
	vm.cpus[3].power=VIRT_GUEST_POWER_ON;
	check(call(&vm,0,KVM_PSCI_FN_CPU_ON,true,3,0x40000000,0)==PSCI_RET_INVALID_PARAMS,
		"legacy CPU_ON of a running vCPU is invalid, not ALREADY_ON");
	check(virt_guest_psci_known(PSCI_0_2_FN_PSCI_VERSION,false)&&
		!virt_guest_psci_known(0xdeadbeef,false)&&
		virt_guest_psci_known(KVM_PSCI_FN_CPU_OFF,true)&&
		!virt_guest_psci_known(PSCI_0_2_FN_CPU_OFF,true),"only implemented functions are known");
}

static void timer_test(void){
	uint64_t hz=virt_guest_counter_hz();
	check(hz>0,"the architected counter has a frequency");
	uint64_t first=virt_guest_counter(),second=virt_guest_counter();
	check(second>=first,"the architected counter does not run backwards");
}

static int guest_services_selftest(void){
	psci_test();
	timer_test();
	log_info("guest services self test done: %u passed, %u failed",passed,failed);
	return failed?1:0;
}

REGISTER_DRIVER_SELFTEST(virt_guest_services,"virt-guest-services",
	"/kernel/virt arm64 guest platform services",guest_services_selftest,SELFTEST_ALLOW_ENODEV);
