/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "wait-semantics-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/signal.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include<kernel/mm/notifier.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/task/syscall.h>
#include<kernel/tests/selftest.h>
#include<platform.h>
#include"task-selftest-private.h"

#define FUTEX_WAIT 0
#define FUTEX_REMAP_ITERATIONS 2000

typedef struct wait_semantics_state{
	completion released;
	int result;
}wait_semantics_state;

typedef struct completion_race_state{
	completion waiter_done;
	int waiter_result;
}completion_race_state;

typedef struct vfork_state{
	wait_queue wait;
	volatile bool done;
	int result;
}vfork_state;

typedef struct futex_state{
	mm_struct*mm;
	uintn_t address;
	uintn_t timeout;
	unsigned reads;
	int result;
}futex_state;

typedef struct futex_remap_state{
	mm_struct*mm;
	file*backing;
	uintn_t address;
	mm_notifier notifier;
	volatile bool stop;
	bool mapped;
	unsigned reads;
	unsigned atomic_reads;
}futex_remap_state;

static bool wait_for_waiter(task*worker,wait_queue*queue){
	uint64_t deadline=timer_read_milliseconds()+1000;
	for(;;){
		bool sleeping;
		sched_lock_acquire();
		sleeping=worker&&worker->state==TASK_SLEEP&&worker->waiting==queue;
		sched_lock_release();
		if(sleeping)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static int futex_fault_read(file*f,void*buffer,size_t length,size_t*reads,off_t*pos){
	futex_state*state=f->private;
	memset(buffer,0,length);
	task_msleep(20);
	__atomic_add_fetch(&state->reads,1,__ATOMIC_RELAXED);
	*reads=length;
	if(pos)*pos+=length;
	return 0;
}

static const file_operations futex_fault_ops={.read=futex_fault_read};

static int futex_remap_read(file*f,void*buffer,size_t length,size_t*reads,off_t*pos){
	futex_remap_state*state=f->private;
	memset(buffer,0,length);
	if(!sched_can_block())__atomic_add_fetch(&state->atomic_reads,1,__ATOMIC_RELAXED);
	else task_msleep(1);
	__atomic_add_fetch(&state->reads,1,__ATOMIC_RELAXED);
	*reads=length;
	if(pos)*pos+=length;
	return 0;
}

static const file_operations futex_remap_ops={.read=futex_remap_read};

static int futex_remap_start(mm_notifier*subscription,const mm_invalidation*range){
	(void)subscription;
	(void)range;
	return 0;
}

static void futex_remap_end(mm_notifier*subscription,const mm_invalidation*range){
	uint64_t deadline;
	(void)subscription;
	if(range->event!=MM_INVALIDATE_POPULATE)return;
	deadline=timer_read_milliseconds()+1;
	while(timer_read_milliseconds()<deadline)cpu_relax();
}

static const mm_notifier_ops futex_remap_notifier_ops={
	.start=futex_remap_start,
	.end=futex_remap_end,
};

static int completion_race_waiter(void*argument){
	completion_race_state*state=argument;
	state->waiter_result=wait_for_completion(&state->waiter_done);
	return state->waiter_result;
}

static bool vfork_ready(void*argument){
	vfork_state*state=argument;
	return __atomic_load_n(&state->done,__ATOMIC_ACQUIRE);
}

static int vfork_waiter(void*argument){
	vfork_state*state=argument;
	state->result=sched_handoff_wait_until(&state->wait,vfork_ready,state);
	return 0;
}

static int futex_fault_worker(void*argument){
	futex_state*state=argument;
	task*current=task_current();
	if(!current)return EINVAL;
	current->mm=mm_ref(state->mm);
	state->result=(int)syscall_dispatch(SYS_futex,state->address,FUTEX_WAIT,
		0,state->timeout,0,0);
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static int futex_remap_futex_worker(void*argument){
	futex_remap_state*state=argument;
	task*current=task_current();
	if(!current)return EINVAL;
	current->mm=mm_ref(state->mm);
	for(unsigned i=0;i<FUTEX_REMAP_ITERATIONS;i++){
		int r=(int)syscall_dispatch(SYS_futex,state->address,FUTEX_WAIT,1,0,0,0);
		if(r!=-EAGAIN&&r!=-EFAULT)break;
		if(!(i%32))task_yield();
	}
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static int futex_remap_worker(void*argument){
	futex_remap_state*state=argument;
	while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)){
		if(state->mapped){
			if(!mm_unmap_area(state->mm,state->address,PAGE_SIZE))
				state->mapped=false;
		}else{
			if(!mm_map_area(state->mm,state->address,PAGE_SIZE,VM_READ,
				VM_PRIVATE,state->backing,0))
				state->mapped=true;
		}
		task_yield();
	}
	return 0;
}

static int interruptible_waiter(void*argument){
	wait_semantics_state*state=argument;
	state->result=wait_for_completion_interruptible(&state->released);
	return 0;
}

static int wait_semantics_self_test(void){
	wait_semantics_state state={.result=-1};
	task*worker;
	int code=-1,joined;
	completion_init(&state.released,"wait-released");
	worker=task_create_kernel_ex("wait-worker",interruptible_waiter,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	worker->signals=signal_state_new();
	if(!worker->signals){
		task_free(worker);
		return ENOMEM;
	}
	if(task_start(worker)){
		task_free(worker);
		return EIO;
	}
	if(!wait_for_waiter(worker,&state.released.wait)){
		check(false,"interruptible completion waiter sleeps");
		signal_send(worker,SIGKILL,SI_KERNEL,0);
		task_join(worker,&code);
		return ETIMEDOUT;
	}
	check(!signal_send(worker,SIGUSR1,SI_KERNEL,0),
		"send an ordinary signal to an interruptible completion waiter");
	joined=task_join(worker,&code);
	check(!joined&&code==0,"interruptible completion wait is interrupted by a signal");
	check(state.result==EINTR,"interruptible completion returns EINTR instead of retrying");
	return state.result==EINTR&&joined==0&&code==0?0:EIO;
}

static int completion_race_self_test(void){
	completion_race_state state={.waiter_result=-1};
	signal_state*signals;
	task*worker;
	int code=-1,joined;
	completion_init(&state.waiter_done,"completion-race-done");
	worker=task_create_kernel_ex("completion-race",completion_race_waiter,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	worker->signals=signal_state_new();
	if(!worker->signals||task_start(worker)!=0){
		task_free(worker);
		return EIO;
	}
	if(!wait_for_waiter(worker,&state.waiter_done.wait)){
		check(false,"completion race waiter sleeps");
		signal_send(worker,SIGKILL,SI_KERNEL,0);
		joined=task_join(worker,&code);
		(void)joined;
		return EIO;
	}
	/*
	 * Publish a nonfatal signal without waking the waiter, then wake it with
	 * the completion. Both conditions are observable when it resumes.
	 */
	signals=worker->signals;
	spinlock_lock(&signals->lock);
	signals->pending|=sigmask(SIGUSR1);
	spinlock_unlock(&signals->lock);
	check(!signal_pending_fatal(worker),"an ordinary signal is not fatal to a killable wait");
	complete(&state.waiter_done);
	joined=task_join(worker,&code);
	check(!joined&&code==0,"a completion waiter completes after its wake");
	check(state.waiter_result==0,"a completion wins over a concurrently pending signal");
	return joined==0&&code==0&&state.waiter_result==0?0:EIO;
}

static int vfork_wait_self_test(void){
	vfork_state state={.wait=wait_queue_initiator("vfork-wait"),.result=-1};
	task*worker;
	int code=-1,joined;
	bool sleeping;
	worker=task_create_kernel_ex("vfork-wait",vfork_waiter,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker)return ENOMEM;
	worker->signals=signal_state_new();
	if(!worker->signals||task_start(worker)!=0){
		task_free(worker);
		return EIO;
	}
	if(!wait_for_waiter(worker,&state.wait)){
		check(false,"vfork waiter sleeps");
		signal_send(worker,SIGKILL,SI_KERNEL,0);
		task_join(worker,&code);
		return ETIMEDOUT;
	}
	check(!signal_send(worker,SIGUSR1,SI_KERNEL,0),"send an ordinary signal to a vfork waiter");
	task_msleep(50);
	sched_lock_acquire();
	sleeping=worker->state==TASK_SLEEP&&worker->waiting==&state.wait;
	sched_lock_release();
	check(sleeping,"an ordinary signal leaves the vfork waiter asleep");
	__atomic_store_n(&state.done,true,__ATOMIC_RELEASE);
	wait_queue_wake_all(&state.wait);
	joined=task_join(worker,&code);
	check(!joined&&code==0,"vfork wait resumes on its completion");
	return sleeping&&state.result==0&&joined==0&&code==0?0:EIO;
}

static int futex_prefault_self_test(void){
	futex_state state={0};
	file*slow=file_new();
	task*worker;
	int code=-1,joined;
	if(!slow)return ENOMEM;
	slow->ops=&futex_fault_ops;
	slow->flags=FILE_READ;
	slow->private=&state;
	state.mm=mm_new();
	state.address=0x3c200000;
	state.timeout=0x3c201000;
	if(!state.mm||mm_map_area(state.mm,state.address,PAGE_SIZE,VM_READ,
		VM_PRIVATE,slow,0)!=0||
		mm_map_area(state.mm,state.timeout,PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0)!=0){
		mm_unref(state.mm);
		file_unref(slow);
		return EIO;
	}
	{
		struct{
			intn_t seconds;
			intn_t nanoseconds;
		}timeout={0,20000000};
		if(mm_copy_to_user(state.mm,state.timeout,&timeout,sizeof(timeout))){
			mm_unref(state.mm);
			file_unref(slow);
			return EIO;
		}
	}
	worker=task_create_kernel_ex("futex-prefault",futex_fault_worker,&state,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		mm_unref(state.mm);
		file_unref(slow);
		return EIO;
	}
	joined=task_join(worker,&code);
	check(!joined&&code==0,"futex wait preloads the user word before locking");
	check(state.result==-ETIMEDOUT,"a slow futex word waits until its deadline");
	check(state.reads>0,"the slow futex word fault path runs");
	mm_unref(state.mm);
	file_unref(slow);
	return joined==0&&code==0&&state.result==-ETIMEDOUT&&state.reads>0?0:EIO;
}

static int futex_remap_self_test(void){
	futex_remap_state state={0};
	task*futex_worker,*remap_worker;
	int code=-1,joined,worker_code=-1;
	bool futex_started=false,remap_started=false;
	if(!(state.mm=mm_new()))return ENOMEM;
	if(!(state.backing=file_new())){
		mm_unref(state.mm);
		return ENOMEM;
	}
	state.backing->ops=&futex_remap_ops;
	state.backing->flags=FILE_READ;
	state.backing->private=&state;
	state.address=0x3c300000;
	if(mm_map_area(state.mm,state.address,PAGE_SIZE,VM_READ,
		VM_PRIVATE,state.backing,0)!=0){
		file_unref(state.backing);
		mm_unref(state.mm);
		return EIO;
	}
	state.mapped=true;
	state.notifier=(mm_notifier){
		.ops=&futex_remap_notifier_ops,
		.private=&state,
		.start=state.address,
		.end=state.address+PAGE_SIZE,
	};
	if(mm_notifier_register(state.mm,&state.notifier)!=0){
		file_unref(state.backing);
		mm_unref(state.mm);
		return EIO;
	}
	futex_worker=task_create_kernel_ex("futex-remap-wait",futex_remap_futex_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	remap_worker=task_create_kernel_ex("futex-remap-map",futex_remap_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!futex_worker||!remap_worker||task_start(futex_worker)!=0)goto fail;
	futex_started=true;
	if(task_start(remap_worker)!=0)goto fail;
	remap_started=true;
	joined=task_join(futex_worker,&code);
	__atomic_store_n(&state.stop,true,__ATOMIC_RELEASE);
	(void)task_join(remap_worker,&worker_code);
	mm_notifier_unregister(&state.notifier);
	check(joined==0&&code==0,"futex remap stress completes");
	check(state.reads>0,"the remapped futex mapping is faulted outside the bucket lock");
	check(state.atomic_reads==0,"no futex file read runs while the bucket lock is held");
	file_unref(state.backing);
	mm_unref(state.mm);
	return joined==0&&code==0&&state.reads>0&&state.atomic_reads==0?0:EIO;
fail:
	if(remap_started){
		__atomic_store_n(&state.stop,true,__ATOMIC_RELEASE);
		(void)task_join(remap_worker,&worker_code);
	}else if(remap_worker)task_free(remap_worker);
	if(futex_started){
		signal_send(futex_worker,SIGKILL,SI_KERNEL,0);
		(void)task_join(futex_worker,&code);
	}else if(futex_worker)task_free(futex_worker);
	mm_notifier_unregister(&state.notifier);
	file_unref(state.backing);
	mm_unref(state.mm);
	return EIO;
}

REGISTER_SELFTEST(
	wait_semantics,"wait-semantics","sched_selftest",
	"interruptible completion signal semantics",wait_semantics_self_test,
	SELFTEST_DEFAULT
);
REGISTER_SELFTEST(
	wait_semantics_futex_prefault,"wait-semantics-futex-prefault","sched_selftest",
	"futex user copy before bucket locking",futex_prefault_self_test,
	SELFTEST_DEFAULT
);
REGISTER_SELFTEST(
	wait_semantics_completion_race,"wait-semantics-completion-race","sched_selftest",
	"completion wake preservation",completion_race_self_test,
	SELFTEST_DEFAULT
);
REGISTER_SELFTEST(
	wait_semantics_vfork,"wait-semantics-vfork","sched_selftest",
	"killable vfork wait",vfork_wait_self_test,
	SELFTEST_DEFAULT
);
REGISTER_SELFTEST(
	wait_semantics_futex_remap,"wait-semantics-futex-remap","sched_selftest",
	"futex remap outside bucket locking",futex_remap_self_test,
	SELFTEST_DEFAULT
);
