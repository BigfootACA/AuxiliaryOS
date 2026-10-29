/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-pan-test"
#include<arch/arm64/uaccess.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<mmu.h>
#include<reference/current_el.h>
#include<platform.h>
#include<reference/esr.h>
#include<reference/sctlr.h>
#include<reference/tcr.h>
#include<reference/ttbr.h>

#define PAN_CPU_MAX (PAGE_SIZE/sizeof(cpu*))
#define PAN_TEST_ADDRESS VIRT_USER_MMAP_BASE
#define PAN_TEST_WAIT_MS 5000

typedef struct pan_probe_result{
	uint64_t faulted;
	uint64_t esr;
	uint64_t far;
	uint64_t value;
}pan_probe_result;

extern void arm64_pan_probe(uint64_t address,pan_probe_result*result);

static unsigned passed,failed;
static volatile bool pan_cpu_done[PAN_CPU_MAX];
static volatile bool pan_cpu_ok[PAN_CPU_MAX];

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool check_cpu(bool success,unsigned index,const char*description){
	if(!success)log_error("FAIL: cpu %u: %s",index,description);
	return check(success,description);
}

static bool pan_policy_ok(void){
	bool supported = uaccess_pan_supported();

	return (!supported || !arm_read_sctlr().SPAN) &&
		!!(uaccess_pan_read() & AARCH64_PSTATE_PAN) == supported;
}

static int pan_cpu_check(void*context){
	cpu*c=context;
	bool ok=pan_policy_ok();
	__atomic_store_n(&pan_cpu_ok[c->index],ok,__ATOMIC_RELEASE);
	__atomic_store_n(&pan_cpu_done[c->index],true,__ATOMIC_RELEASE);
	return 0;
}

static unsigned cpu_policy_tests(void){
	cpu*current=cpu_get_current();
	bool queued[PAN_CPU_MAX]={0};
	unsigned online=0;
	if(!check(current&&pan_policy_ok(),"current CPU follows the PAN feature policy"))return 0;
	memzero((void*)pan_cpu_done,sizeof(pan_cpu_done));
	memzero((void*)pan_cpu_ok,sizeof(pan_cpu_ok));
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		bool accepted=false;
		uint64_t deadline=timer_read_milliseconds()+PAN_TEST_WAIT_MS;
		if(!c||c->status!=CPU_RUNNING||c==current)continue;
		online++;
		while(true){
			runnable_t*empty=NULL;
			if(__atomic_compare_exchange_n(&c->todo,&empty,pan_cpu_check,false,
				__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
				accepted=true;
				break;
			}
			if(timer_read_milliseconds()>=deadline){
				check_cpu(false,c->index,"cross-CPU policy check could not be queued");
				break;
			}
			task_msleep(1);
		}
		if(!accepted)continue;
		queued[i]=true;
		sched_kick_cpu(c->index);
	}
	online++;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		uint64_t deadline=timer_read_milliseconds()+PAN_TEST_WAIT_MS;
		if(!queued[i])continue;
		while(!__atomic_load_n(&pan_cpu_done[i],__ATOMIC_ACQUIRE)){
			if(timer_read_milliseconds()>=deadline){
				check_cpu(false,c->index,"cross-CPU policy check timed out");
				break;
			}
			task_msleep(1);
		}
		if(__atomic_load_n(&pan_cpu_done[i],__ATOMIC_ACQUIRE))
			check_cpu(__atomic_load_n(&pan_cpu_ok[i],__ATOMIC_ACQUIRE),c->index,
				"every online CPU follows the PAN feature policy");
	}
	return online;
}

static bool user_alias_tests(void){
	mm_struct*mm=mm_new();
	bool active=false,prepared=false,ok=true;
	uint64_t value=UINT64_C(0x1122334455667788),read=0;
	pan_probe_result probe={0};
	ttbr_data lower,upper;
	tcr_data control;
	uintn_t flags=arm_read_daif();
	if(!check(mm!=NULL,"allocate a private user address space"))return false;
	if(mm_map_area(mm,PAN_TEST_ADDRESS,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)||mm_write_user(mm,PAN_TEST_ADDRESS,&value,sizeof(value))){
		check(false,"prepare a real user-accessible anonymous page");
		goto done;
	}
	prepared=true;
	lower=arm_read_ttbr0_el1();
	upper=arm_read_ttbr1_el1();
	control=arm_read_tcr_el1();
	flags=arch_local_irq_save();
	arch_mmu_activate(mm->root);
	active=true;
	ok&=check(pan_policy_ok(),"mapping a user address space preserves the policy");
	uaccess_scope scope=uaccess_enter();
	ok&=check(!(uaccess_pan_read()&AARCH64_PSTATE_PAN)||
		!uaccess_pan_supported(),"uaccess scope clears PAN when supported");
	ok&=check(arch_irqs_disabled(),"uaccess scope keeps the CPU from switching tasks");
	volatile uint64_t*alias=(volatile uint64_t*)(uintn_t)PAN_TEST_ADDRESS;
	read=*alias;
	*alias=UINT64_C(0x8877665544332211);
	uaccess_exit(scope);
	ok&=check(read==value,"a scoped EL1 load reads the user-accessible page");
	ok&=check(pan_policy_ok(),"leaving a uaccess scope restores the policy");
	if(uaccess_pan_supported()){
		arm64_pan_probe(PAN_TEST_ADDRESS,&probe);
		ok&=check(probe.faulted==1,"a raw EL1 load from a user page faults");
		ok&=check(probe.esr>>26==ESR_EC_CUR_EL_DATA_ABRT,
			"the raw user-page access reports a current-EL data abort");
		uint64_t fsc=probe.esr&0x3f;
		ok&=check(fsc>=ESR_ISS_FSC_PERMISSION_L0&&fsc<=ESR_ISS_FSC_PERMISSION_L3,
			"PAN raises a permission fault rather than a translation fault");
		ok&=check(probe.far==PAN_TEST_ADDRESS,"the PAN fault reports the accessed user address");
		ok&=check(pan_policy_ok(),"the recovered PAN fault leaves the policy enabled");
	}else{
		arm64_pan_probe(PAN_TEST_ADDRESS,&probe);
		ok&=check(probe.faulted==0,"without PAN, an EL1 load reads the user page");
		ok&=check(probe.value==UINT64_C(0x44332211),
			"without PAN, the EL1 load observes the scoped store");
	}
done:
	if(active){
		arm_write_ttbr0_el1(lower);
		arm_write_ttbr1_el1(upper);
		arm_write_tcr_el1(control);
		arm_inv_tlb_el1();
	}
	arch_local_irq_restore(flags);
	if(prepared){
		read=0;
		ok&=check(mm_copy_from_user(mm,&read,PAN_TEST_ADDRESS,sizeof(read))==0&&
			read==UINT64_C(0x8877665544332211),
			"the user-copy helper observes the scoped store");
	}
	mm_unref(mm);
	return ok;
}

typedef struct pan_switch_probe{
	bool before;
	bool after;
}pan_switch_probe;

static int pan_switch_worker(void*context){
	pan_switch_probe*probe=context;
	probe->before=pan_policy_ok();
	for(unsigned i=0;i<16;i++)task_yield();
	probe->after=pan_policy_ok();
	return 0;
}

static void task_switch_tests(void){
	pan_switch_probe probe={0};
	cpu*current=cpu_get_current();
	if(!check(current!=NULL,"locate the current CPU for the switch test"))return;
	task*worker=task_create_kernel_ex("pan-switch",pan_switch_worker,&probe,
		TASK_PRIORITY_DEFAULT,false);
	int code=EINPROGRESS,error;
	if(!check(worker!=NULL,"create a kernel task for the switch test"))return;
	if((error=task_bind_cpu(worker,current->index))){
		check(false,"bind the switch-test task to the current CPU");
		task_free(worker);
		return;
	}
	if((error=task_start(worker))){
		check(false,"start the switch-test task");
		task_free(worker);
		return;
	}
	check(!task_join(worker,&code)&&!code,"join across a real task switch");
	check(probe.before&&probe.after,"the PAN policy survives a task switch");
	check(pan_policy_ok(),"the scheduler preserves the PAN policy");
}

static int selftest(void){
	passed=failed=0;
	log_info("PAN state 0x%"FMT_H64", SCTLR 0x%"FMT_H64", supported=%u",
		uaccess_pan_read(),arm_read_sctlr().value,uaccess_pan_supported());
	check(pan_policy_ok(),"boot policy matches FEAT_PAN");
	cpu_policy_tests();
	user_alias_tests();
	task_switch_tests();
	log_info("ARM64 PAN self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:ENOTSUP*!uaccess_pan_supported();
}

REGISTER_DRIVER_SELFTEST(arm64_pan,"arm64-pan","EL1 PAN policy and user aliases",
	selftest,SELFTEST_ALLOW_ENOTSUP);
