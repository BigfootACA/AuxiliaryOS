/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-register-hardening-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<arch/arm64/platform.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

extern uintn_t arm_read_mpidr(void);
extern uint8_t setupcode_start[],setupcode_end[];

#define ARM64_REGISTER_POLICY_SAMPLE_COUNT (PAGE_SIZE/sizeof(cpu*))
#define ARM64_REGISTER_POLICY_TEST_WAIT_MS 5000
#define CPACR_EL1_FPEN (UINT64_C(3)<<20)
#define CPACR_EL1_SMEN (UINT64_C(3)<<24)
#define CPACR_EL1_ZEN (UINT64_C(3)<<16)
#define MDSCR_EL1_TDCC (UINT64_C(1)<<12)
#define MDSCR_EL1_TXfull (UINT64_C(1)<<29)
typedef struct arm64_register_policy_sample{
	uint64_t cpacr;
	uint64_t cntkctl;
	uint64_t pmuserenr;
	uint64_t mdscr;
	uint64_t cpu;
}arm64_register_policy_sample;
static bool policy_sample_done[ARM64_REGISTER_POLICY_SAMPLE_COUNT];
static bool policy_boot_ok[ARM64_REGISTER_POLICY_SAMPLE_COUNT];
static bool policy_reset_ok[ARM64_REGISTER_POLICY_SAMPLE_COUNT];
static arm64_register_policy_sample policy_boot[ARM64_REGISTER_POLICY_SAMPLE_COUNT];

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

static bool policy_has_pmu(void){
	uint64_t dfr;
	__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(dfr));
	unsigned version=(dfr>>8)&15;
	return version&&version!=15;
}

static bool policy_sample(arm64_register_policy_sample*sample){
	sample->cpu=arm_read_mpidr();
	__asm__ volatile("mrs %0,cpacr_el1":"=r"(sample->cpacr));
	__asm__ volatile("mrs %0,cntkctl_el1":"=r"(sample->cntkctl));
	sample->pmuserenr=0;
	if(policy_has_pmu())__asm__ volatile("mrs %0,pmuserenr_el0":"=r"(sample->pmuserenr));
	__asm__ volatile("mrs %0,mdscr_el1":"=r"(sample->mdscr));
	return (sample->cpacr&~(CPACR_EL1_SMEN|CPACR_EL1_ZEN))==CPACR_EL1_FPEN&&
		!sample->cntkctl&&!sample->pmuserenr&&
		(sample->mdscr&~MDSCR_EL1_TXfull)==MDSCR_EL1_TDCC;
}

static bool policy_call_preserves_argument(void){
	register uintn_t argument __asm__("x0")=(uintn_t)cpu_get_current();
	uintn_t expected=argument;
	__asm__ volatile("bl arm64_register_policy":"+r"(argument)::"x16","x30","cc","memory");
	return argument==expected;
}

static int policy_apply_cpu(void*context){
	cpu*c=context;
	uintn_t flags=irq_save();
	policy_boot_ok[c->index]=policy_sample(&policy_boot[c->index])&&
		(policy_boot[c->index].cpu&UINT64_C(0xff00ffffff))==
		(c->cpu_id&UINT64_C(0xff00ffffff));
	__asm__ volatile("msr cpacr_el1,%0"::"r"(UINT64_C(0)));
	__asm__ volatile("msr cntkctl_el1,%0"::"r"(UINT64_C(1)));
	if(policy_has_pmu())__asm__ volatile("msr pmuserenr_el0,%0"::"r"(UINT64_C(1)));
	__asm__ volatile("msr mdscr_el1,xzr\n\tisb":::"memory");
	arm64_register_policy();
	arm64_register_policy_sample sample={0};
	policy_reset_ok[c->index]=policy_sample(&sample);
	__atomic_store_n(&policy_sample_done[c->index],true,__ATOMIC_RELEASE);
	irq_restore(flags);
	return 0;
}

static int run(void){
	unsigned present=0,online=0;
	passed=failed=0;
	uintn_t policy=(uintn_t)arm64_register_policy;
	check(policy>=(uintn_t)setupcode_start&&policy<(uintn_t)setupcode_end,
		"register policy is inside the executable early setup section");
	arm64_register_policy_sample sample={0};
	check_sample(policy_sample(&sample),"current CPU follows the firmware register policy",&sample);
	for(size_t i=0;i<ARM64_REGISTER_POLICY_SAMPLE_COUNT;i++){
		policy_sample_done[i]=false;
		policy_boot_ok[i]=policy_reset_ok[i]=false;
		cpu*c=cpus_virt_map[i];
		if(!c)continue;
		present++;
		if(c->status==CPU_RUNNING)online++;
		else log_error("FAIL: CPU %"FMT_UN" did not come online",c->index);
	}
	log_info("ARM64 register policy CPUs: %u/%u online",online,present);
	check(present&&online==present,"every discovered CPU is online");
	uintn_t flags=irq_save();
	cpu*current=cpu_get_current();
	if(current)policy_apply_cpu(current);
	irq_restore(flags);
	if(!check(current!=NULL,"the test runs on a known CPU"))return EIO;
	for(size_t i=0;i<ARM64_REGISTER_POLICY_SAMPLE_COUNT;i++){
		cpu*c=cpus_virt_map[i];
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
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
		while(!__atomic_load_n(&policy_sample_done[i],__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		if(!check(__atomic_load_n(&policy_sample_done[i],__ATOMIC_ACQUIRE),
			"every online CPU reports its register policy"))continue;
		check_sample(policy_boot_ok[i],"CPU boot policy is correct before reapplication",&policy_boot[i]);
		check(policy_reset_ok[i],"every online CPU restores perturbed registers");
	}
	check(policy_call_preserves_argument(),"register policy preserves the secondary CPU argument");
	log_info("ARM64 register hardening self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_register_hardening,"arm64-register-hardening",
	"ARM64 firmware register policy",run,SELFTEST_DEFAULT);
