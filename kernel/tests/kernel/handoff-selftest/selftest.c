/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "handoff-test"
#include<kernel/tests/selftest.h>
#include"handoff-test-private.h"
#include"../../../task/sched/handoff-diagnostics.h"

static unsigned passed,failed;

bool handoff_check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct affinity_probe{
	unsigned first;
	unsigned second;
	int destination;
	int error;
}affinity_probe;

static int affinity_worker(void*context){
	affinity_probe*probe=context;
	probe->first=cpu_get_current()->index;
	probe->error=task_bind_cpu(task_current(),probe->destination);
	selftest_wait_while_state(!probe->error&&cpu_get_current()->index!=(unsigned)probe->destination,
		"cpu=%u expected=%d error=%d",(unsigned)cpu_get_current()->index,probe->destination,probe->error)task_yield();
	probe->second=cpu_get_current()->index;
	return 0;
}

static int secondary_index(void){
	for(unsigned i=1;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)return i;
	return 0;
}

static void binding_test(void){
	int ap=secondary_index();
	affinity_probe probe={.destination=0,.error=EINPROGRESS};
	task*worker=task_create_kernel_ex("handoff-affinity",affinity_worker,&probe,TASK_PRIORITY_DEFAULT,false);
	if(!handoff_check(worker!=NULL,"prepare a real CPU-bound kernel thread"))return;
	handoff_check(task_bind_cpu(worker,-2)==EINVAL,"reject an invalid CPU binding without queue mutation");
	handoff_check(!task_bind_cpu(worker,ap),"bind a new kernel thread to the selected online CPU");
	int index=-1;
	handoff_check(!task_get_cpu_binding(worker,&index)&&index==ap,"query the actual CPU binding");
	if(!handoff_check(!task_start(worker),"enqueue the bound thread")){
		task_free(worker);
		return;
	}
	handoff_check(!task_join(worker,NULL)&&!probe.error,"join the thread after it migrates to the BSP");
	handoff_check(probe.first==(unsigned)ap&&probe.second==0,"the scheduler executes both requested CPU bindings");
}

static int unused_worker(void*context){
	(void)context;
	return 0;
}

static void freeze_test(void){
	handoff_worker cooperative={0},uncooperative={0};
	handoff_user user={0};
	sched_handoff*first=NULL,*retry=NULL,*competing=NULL;
	int original=-2,after=-2;
	(void)task_get_cpu_binding(task_current(),&original);
	if(!handoff_check(handoff_worker_start(&cooperative,true,secondary_index()),"start a cooperative kernel thread"))goto done;
	if(!handoff_check(handoff_worker_start(&uncooperative,false,-1),"start a thread without a safe checkpoint"))goto done;
	if(!handoff_check(handoff_user_start(&user),"start a real EL0 spinner with shared physical counters"))goto done;
	handoff_check(handoff_wait_counter(&cooperative.counter,0),"cooperative kernel code makes progress before freezing");
	uint32_t*user_counter=mm_pinned_data(user.memory)+PAGE_SIZE+sizeof(uint32_t);
	handoff_check(handoff_wait_counter(user_counter,0),"the EL0 spinner executes independently before freezing");
	first=sched_handoff_prepare();
	competing=sched_handoff_prepare();
	if(!handoff_check(first&&competing,"prepare two owned handoff tokens before reserving the machine"))goto done;
	if(!handoff_check(!sched_handoff_begin(first,selftest_wait_budget()),"reserve the machine and rendezvous the owner on BSP"))goto done;
	handoff_check(cpu_get_current()->index==0,"handoff coordinator really resumes on CPU0");
	handoff_check(sched_handoff_begin(competing,selftest_wait_budget())==EBUSY,"only one machine handoff can hold the scheduler reservation");
	handoff_check(sched_handoff_destroy(first)==EBUSY,"an active handoff token cannot be destroyed");
	task*fresh=task_create_kernel_ex("handoff-blocked-start",unused_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(handoff_check(fresh!=NULL,"prepare a new task while the reservation is held")){
		int started=task_start(fresh);
		handoff_check(started==EBUSY&&fresh->state==TASK_NEW,"block task publication without changing the new task's state");
		if(!started)task_join(fresh,NULL);
		else task_free(fresh);
	}
	handoff_check(sched_handoff_commit(first)==EBUSY,"irreversible stop requires fully frozen threads and parked CPUs");
	int error=sched_handoff_freeze(first,80);
	handoff_check(error==ETIMEDOUT,"a noncooperating kernel thread prevents unsafe machine freeze");
	sched_handoff_info info={0};
	handoff_check(!sched_handoff_query(first,&info)&&info.state==SCHED_HANDOFF_CANCELLED&&info.error==ETIMEDOUT,"timeout cancels and records its exact reason");
	handoff_check(
		sched_handoff_last_failure.sequence&&sched_handoff_last_failure.owner==task_current()->pid&&
		sched_handoff_last_failure.blocking==info.blocking_task&&sched_handoff_last_failure.reason==info.blocking_reason,
		"timeout preserves the blocker snapshot before rollback changes its state"
	);
	handoff_check(sched_handoff_last_failure.frame_count<=SCHED_HANDOFF_DIAGNOSTIC_FRAMES,"saved failure frames stay bounded");
	if(info.blocking_reason==SCHED_HANDOFF_BLOCK_UNFROZEN)handoff_check(
		!sched_handoff_last_failure.on_cpu&&sched_handoff_last_failure.frame_count>0,
		"an off-CPU blocked worker retains its actual kernel stack"
	);
	bool named=false,blockers_only=true;
	for(unsigned i=0;i<sched_handoff_last_failure.unfrozen_count;i++){
		task*t=task_find_get(sched_handoff_last_failure.unfrozen[i].pid);
		if(t==uncooperative.thread)named=true;
		if(t&&t->handoff_late&&!t->handoff_busy)blockers_only=false;
		task_put(t);
	}
	handoff_check(named&&blockers_only,"the unfrozen list names the blocker and leaves out idle late workers");
	handoff_check(!sched_handoff_cancel(first),"cancelling an already timed-out request is harmless");
	handoff_check(!sched_handoff_query(first,&info)&&info.error==ETIMEDOUT,"repeated cancellation preserves the original timeout reason");
	uint32_t previous=__atomic_load_n(&cooperative.counter,__ATOMIC_ACQUIRE);
	handoff_check(handoff_wait_counter(&cooperative.counter,previous),"timeout rollback resumes the previously frozen kernel thread");
	previous=handoff_user_count(&user);
	handoff_check(handoff_wait_counter(user_counter,previous),"timeout rollback resumes the saved EL0 exception frame");
	(void)task_get_cpu_binding(task_current(),&after);
	handoff_check(after==original,"rollback restores the coordinator's previous CPU binding");
	handoff_worker_stop(&uncooperative);
	retry=sched_handoff_prepare();
	if(!handoff_check(retry!=NULL,"prepare a new request after timeout rollback"))goto done;
	if(!handoff_check(!sched_handoff_begin(retry,selftest_wait_budget()),"retry BSP reservation after rollback"))goto done;
	if(!handoff_check(!sched_handoff_freeze(retry,selftest_wait_budget()),"freeze kernel and EL0 threads and park all secondary idle CPUs"))goto done;
	handoff_check(!sched_handoff_query(retry,&info)&&info.state==SCHED_HANDOFF_FROZEN,"publish the fully frozen scheduler state");
	handoff_check(info.participants==info.frozen&&info.secondary_cpus==info.parked_cpus,"every thread is off CPU and every AP acknowledged idle parking");
	previous=__atomic_load_n(&cooperative.counter,__ATOMIC_ACQUIRE);
	uint32_t user_previous=handoff_user_count(&user);
	uint64_t inventory=mm_inventory_version();
	(void)task_wake(cooperative.thread);
	task_msleep(20);
	handoff_check(__atomic_load_n(&cooperative.counter,__ATOMIC_ACQUIRE)==previous,"spurious wake cannot run a frozen kernel thread");
	handoff_check(handoff_user_count(&user)==user_previous,"the stopped EL0 instruction loop does not execute while frozen");
	handoff_check(mm_inventory_version()==inventory,"query, spurious wake and frozen waiting allocate no physical memory");
	handoff_check(!sched_handoff_cancel(retry)&&!sched_handoff_cancel(retry),"cancellation is idempotent after complete freeze");
	handoff_check(handoff_wait_counter(&cooperative.counter,previous),"thaw restores a thread whose freeze wait was detached by a spurious wake");
	handoff_check(handoff_wait_counter(user_counter,user_previous),"thaw restores the real user context and its page table");
	(void)task_get_cpu_binding(task_current(),&after);
	handoff_check(after==original,"successful freeze cancellation restores binding too");
done:
	if(retry){
		(void)sched_handoff_cancel(retry);
		handoff_check(!sched_handoff_destroy(retry),"release retry token after rollback");
	}
	if(first){
		(void)sched_handoff_cancel(first);
		handoff_check(!sched_handoff_destroy(first),"release the failed request's owner reference");
	}
	if(competing)handoff_check(!sched_handoff_destroy(competing),"release unused competing request");
	handoff_worker_stop(&uncooperative);
	handoff_worker_stop(&cooperative);
	handoff_user_stop(&user);
}

typedef struct exiting_owner{
	completion entered;
	sched_handoff*token;
	uint32_t exit;
	int error;
}exiting_owner;

static int owner_worker(void*context){
	exiting_owner*owner=context;
	owner->token=sched_handoff_prepare();
	owner->error=owner->token?sched_handoff_begin(owner->token,selftest_wait_budget()):ENOMEM;
	if(!owner->error)owner->error=sched_handoff_request_freeze(owner->token);
	complete(&owner->entered);
	selftest_wait_while(!__atomic_load_n(&owner->exit,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static void owner_exit_test(void){
	handoff_worker peer={0};
	exiting_owner owner={.error=EINPROGRESS};
	task*thread=NULL;
	if(!handoff_check(handoff_worker_start(&peer,true,-1),"start a peer for owner-exit rollback"))return;
	completion_init(&owner.entered,"handoff-owner-entered");
	thread=task_create_kernel_ex("handoff-exiting-owner",owner_worker,&owner,TASK_PRIORITY_DEFAULT,false);
	if(!handoff_check(thread!=NULL,"create an independent handoff owner"))goto done;
	if(!handoff_check(!task_start(thread),"start the independent owner")){
		task_free(thread);
		thread=NULL;
		goto done;
	}
	bool entered=!selftest_wait_completion(&owner.entered);
	handoff_check(entered&&!owner.error&&owner.token,"independent owner reserves BSP scheduler handoff");
	if(entered&&!owner.error){
		handoff_check(sched_handoff_cancel(owner.token)==EPERM,"another thread cannot cancel the active owner's transaction");
		sched_handoff_info info={0};
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when info.frozen",__FILE__,__LINE__);
			do{
				sched_handoff_query(owner.token,&info);
				if(info.frozen)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		handoff_check(info.frozen>0,"the owner's peer has acknowledged a safe checkpoint");
	}
	uint32_t previous=__atomic_load_n(&peer.counter,__ATOMIC_ACQUIRE);
	__atomic_store_n(&owner.exit,1,__ATOMIC_RELEASE);
	handoff_check(!task_join(thread,NULL),"owner can exit without leaving a global freeze reservation");
	thread=NULL;
	if(owner.token){
		sched_handoff_info info;
		handoff_check(
			!sched_handoff_query(owner.token,&info)&&info.state==SCHED_HANDOFF_CANCELLED&&info.error==ECANCELED,
			"owner exit cancels the active transaction automatically"
		);
		handoff_check(!sched_handoff_destroy(owner.token),"drop the retained owner after automatic cancellation");
		owner.token=NULL;
	}
	handoff_check(handoff_wait_counter(&peer.counter,previous),"owner exit resumes its previously frozen peer");
done:
	handoff_worker_stop(&peer);
}

static int handoff_selftest(void){
	if(cmdline_lookup("handoff_scheduler_test")<0)return ENOTSUP;
	passed=failed=0;
	binding_test();
	handoff_migration_timeout_test();
	freeze_test();
	handoff_stopped_test();
	owner_exit_test();
	handoff_mutex_test();
	handoff_unix_test();
	handoff_park_test();
	log_info("scheduler handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int handoff_stuck_control(void){
	handoff_worker blocker={0};
	if(!handoff_worker_start(&blocker,false,-1))return ENOMEM;
	if(!handoff_wait_counter(&blocker.counter,0))return EIO;
	sched_handoff*token=sched_handoff_prepare();
	int error=token?sched_handoff_begin(token,selftest_wait_budget()):ENOMEM;
	if(!error)error=sched_handoff_freeze(token,selftest_wait_budget());
	if(token){
		sched_handoff_cancel(token);
		sched_handoff_destroy(token);
	}
	handoff_worker_stop(&blocker);
	if(!error)log_error("FAIL: uncooperative task unexpectedly froze");
	return error?:EIO;
}

REGISTER_DRIVER_SELFTEST(handoff,"sched-handoff","scheduler BSP and reversible freeze tests",handoff_selftest,SELFTEST_ALLOW_ENOTSUP);
REGISTER_DRIVER_SELFTEST(handoff_stuck,"sched-handoff-stuck",
	"Uncooperative freeze diagnostic control",handoff_stuck_control,SELFTEST_EXPLICIT);
