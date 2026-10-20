/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../task/task.h"
#undef TAG
#define TAG "efi-translation-test"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>

static unsigned passed,failed;

typedef struct translation_worker{
	efi_domain*domain;
	uint64_t value;
	unsigned done;
	bool reader;
}translation_worker;

static bool check(bool result,const char*description){
	if(result)passed++;
	else failed++,log_error("FAIL: %s",description);
	return result;
}

static int translation_worker_run(void*argument){
	translation_worker*worker=argument;
	int error;
	if(worker->reader){
		efi_arm64_cpu_state*state;
		error=efi_arm64_cpu_begin(worker->domain,&state);
		if(!error){
			worker->value=state->translation.registers[ARM64_STAGE1_MAIR];
			efi_arm64_cpu_run_acquire_locked(state);
			efi_arm64_cpu_end(state);
			efi_arm64_cpu_run_release(state);
		}
	}else error=efi_arm64_cpu_write(worker->domain,ARM64_STAGE1_MAIR,worker->value);
	__atomic_store_n(&worker->done,1,__ATOMIC_RELEASE);
	return error;
}

static task*start_worker(const char*name,translation_worker*worker){
	task*child=task_create_kernel_ex(name,translation_worker_run,worker,TASK_PRIORITY_DEFAULT,false);
	if(child&&task_start(child)){
		task_free(child);
		return NULL;
	}
	return child;
}

static bool wait_for_queue(task*child,wait_queue*queue){
	uint64_t deadline=timer_read_milliseconds()+1000;
	do{
		sched_lock_acquire();
		bool waiting=child->waiting==queue&&child->state==TASK_SLEEP;
		sched_lock_release();
		if(waiting)return true;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
	return false;
}

static int translation_lease_selftest(void){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL1);
	if(!domain)return errno?:ENOMEM;
	passed=failed=0;
	efi_arm64_cpu_state*state=NULL;
	task*writer=NULL,*reader=NULL;
	unsigned leases=0;
	translation_worker write={.domain=domain},read={.domain=domain,.reader=true};
	if(!check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_begin(domain,&state),"prepare an independent Runtime translation model"))goto done;
	check(!state->mmu_warned&&!state->mmu_write_notified&&!state->mmu_pending&&
		!efi_arm64_cpu_unchanged_writes_allowed(state),"a fresh Runtime has not consumed its mandatory first-write notification");
	state->mmu_warned=true;
	state->mmu_pending=true;
	check(!efi_arm64_cpu_unchanged_writes_allowed(state),"a pending write cannot accelerate before its warning is logged");
	state->mmu_warned=false;
	state->mmu_pending=false;
	uint64_t original=state->translation.registers[ARM64_STAGE1_MAIR];
	write.value=original^UINT64_C(0x100);
	efi_arm64_cpu_run_acquire_locked(state);
	efi_arm64_cpu_run_acquire_locked(state);
	leases=2;
	efi_arm64_cpu_end(state);
	writer=start_worker("efi-translation-writer",&write);
	if(!check(writer!=NULL,"start a writer while two native run snapshots are leased"))goto done;
	check(wait_for_queue(writer,&state->translation_idle),"the writer sleeps on the translation drain queue");
	reader=start_worker("efi-translation-reader",&read);
	if(!check(reader!=NULL,"start a later snapshot reader behind the writer"))goto done;
	check(wait_for_queue(reader,&domain->lifecycle_lock.wait),"the waiting writer prevents later readers overtaking publication");
	efi_arm64_cpu_run_release(state);
	leases--;
	task_msleep(1);
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	bool retained=state->translation_runs==1&&state->translation.registers[ARM64_STAGE1_MAIR]==original;
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	check(
		retained&&!state->mmu_write_notified&&!__atomic_load_n(&write.done,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&read.done,__ATOMIC_ACQUIRE),
		"one remaining run keeps the complete shared bank stable and both workers blocked"
	);
done:
	while(leases){
		efi_arm64_cpu_run_release(state);
		leases--;
	}
	int result=-1;
	if(writer)check(!task_join(writer,&result)&&!result,"the final returning run wakes and completes the writer");
	if(reader)check(!task_join(reader,&result)&&!result&&read.value==write.value,"the later reader observes the newly published register bank");
	if(state&&writer){
		if(check(!efi_arm64_cpu_begin(domain,&state),"reacquire the drained translation model")){
			check(!state->translation_runs&&state->mmu_warned&&state->mmu_write_notified&&state->mmu_pending&&
				efi_arm64_cpu_unchanged_writes_allowed(state),
				"the warning is published before leased unchanged-write assistance becomes eligible");
			efi_arm64_cpu_end(state);
		}
		check(efi_arm64_cpu_write(domain,ARM64_STAGE1_TTBR0,0)==EFAULT,"drained writers still enforce root ownership and validity");
	}
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	log_info("EFI translation lease self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_translation_lease,"efi-translation-lease","shared EFI translation leases and publication",translation_lease_selftest,SELFTEST_ALLOW_ENOTSUP
);
