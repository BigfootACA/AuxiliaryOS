/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-register-hardening-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<arch/arm64/platform.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

extern uintn_t arm_read_mpidr(void);

#define ARM64_REGISTER_POLICY_SAMPLE_COUNT (PAGE_SIZE/sizeof(cpu*))
#define ARM64_REGISTER_POLICY_TEST_WAIT_MS 5000
typedef struct arm64_register_policy_sample{
	uint64_t cpacr;
	uint64_t cntkctl;
	uint64_t pmuserenr;
	uint64_t mdscr;
	uint64_t cpu;
}arm64_register_policy_sample;
static volatile bool policy_sample_done[ARM64_REGISTER_POLICY_SAMPLE_COUNT];
static volatile bool policy_sample_ok[ARM64_REGISTER_POLICY_SAMPLE_COUNT];

static unsigned passed,failed;
static bool check_sample(bool success,const char*description,const arm64_register_policy_sample*sample){
	if(success)passed++;
	else failed++,log_error("FAIL: %s (cpacr=%#llx cntkctl=%#llx pmuserenr=%#llx mdscr=%#llx cpu=%#llx)",
		description,(unsigned long long)sample->cpacr,(unsigned long long)sample->cntkctl,
		(unsigned long long)sample->pmuserenr,(unsigned long long)sample->mdscr,(unsigned long long)sample->cpu);
	return success;
}

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool policy_sample(arm64_register_policy_sample*sample){
	sample->cpu=arm_read_mpidr();
	__asm__ volatile("mrs %0,cpacr_el1":"=r"(sample->cpacr));
	__asm__ volatile("mrs %0,cntkctl_el1":"=r"(sample->cntkctl));
	__asm__ volatile("mrs %0,pmuserenr_el0":"=r"(sample->pmuserenr));
	__asm__ volatile("mrs %0,mdscr_el1":"=r"(sample->mdscr));
	return (sample->cpacr&UINT64_C(0x300000))==UINT64_C(0x300000)&&
		!sample->cntkctl&&!sample->pmuserenr&&sample->mdscr==(UINT64_C(1)<<12);
}

static int policy_apply_cpu(void*context){
	cpu*c=context;
	__asm__ volatile("msr cpacr_el1,%0"::"r"(UINT64_C(0)));
	__asm__ volatile("msr cntkctl_el1,%0"::"r"(UINT64_C(1)));
	__asm__ volatile("msr pmuserenr_el0,%0"::"r"(UINT64_C(1)));
	__asm__ volatile("msr mdscr_el1,%0"::"r"(UINT64_C(0x800)));
	arm64_register_policy();
	arm64_register_policy_sample sample={0};
	policy_sample_ok[c->index]=policy_sample(&sample);
	__atomic_store_n(&policy_sample_done[c->index],true,__ATOMIC_RELEASE);
	return 0;
}

static int run(void){
	uint64_t cpacr=0,cntkctl=0,pmuserenr=0,mdscr=0;
	__asm__ volatile("mrs %0,cpacr_el1":"=r"(cpacr));
	__asm__ volatile("mrs %0,cntkctl_el1":"=r"(cntkctl));
	__asm__ volatile("mrs %0,pmuserenr_el0":"=r"(pmuserenr));
	__asm__ volatile("mrs %0,mdscr_el1":"=r"(mdscr));
	arm64_register_policy_sample sample={.cpacr=cpacr,.cntkctl=cntkctl,.pmuserenr=pmuserenr,.mdscr=mdscr};
	check_sample(policy_sample(&sample),"current CPU follows the firmware register policy",&sample);
	for(size_t i=0;i<ARM64_REGISTER_POLICY_SAMPLE_COUNT;i++){
		policy_sample_done[i]=false;
		policy_sample_ok[i]=false;
	}
	for(size_t i=0;i<ARM64_REGISTER_POLICY_SAMPLE_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		bool queued=false;
		uint64_t deadline=timer_read_milliseconds()+ARM64_REGISTER_POLICY_TEST_WAIT_MS;
		while(!queued&&timer_read_milliseconds()<deadline){
			runnable_t*empty=NULL;
			if(__atomic_compare_exchange_n(&c->todo,&empty,policy_apply_cpu,false,
				__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))queued=true;
			else task_msleep(1);
		}
		check(queued,"register policy is queued on every online CPU");
		if(queued)sched_kick_cpu(c->index);
	}
	for(size_t i=0;i<ARM64_REGISTER_POLICY_SAMPLE_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING)continue;
		uint64_t deadline=timer_read_milliseconds()+ARM64_REGISTER_POLICY_TEST_WAIT_MS;
		while(!policy_sample_done[i]&&timer_read_milliseconds()<deadline)task_msleep(1);
		check(policy_sample_done[i],"every online CPU reports its register policy");
		check(policy_sample_ok[i],"every online CPU applies the firmware register policy");
	}
	log_info("ARM64 register hardening self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_register_hardening,"arm64-register-hardening",
	"ARM64 firmware register policy",run,SELFTEST_DEFAULT);
