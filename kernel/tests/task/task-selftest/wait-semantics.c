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
	unsigned reads;
	unsigned atomic_reads;
	unsigned iterations,remaps;
	bool remap_failed;
}futex_remap_state;

static bool wait_for_waiter(task*worker,wait_queue*queue){
	selftest_wait wait=selftest_wait_begin("worker enters expected wait queue",__FILE__,__LINE__);
	for(;;){
		bool sleeping;
		sched_lock_acquire();
		sleeping=worker&&worker->state==TASK_SLEEP&&worker->waiting==queue;
		unsigned state=worker?(unsigned)worker->state:UINT_MAX;
		void*waiting=worker?worker->waiting:NULL;
		sched_lock_release();
		if(sleeping)return true;
		selftest_wait_check(&wait,true,"task=%p state=%u waiting=%p expected=%p",worker,state,waiting,queue);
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
	__atomic_add_fetch(&state->reads,1,__ATOMIC_RELAXED);
	*reads=length;
	if(pos)*pos+=length;
	return 0;
}

static const file_operations futex_remap_ops={.read=futex_remap_read};

static int futex_remap(futex_remap_state*state){
	int r=mm_unmap_area(state->mm,state->address,PAGE_SIZE);
	if(!r)r=mm_map_area(state->mm,state->address,PAGE_SIZE,VM_READ,
		VM_PRIVATE,state->backing,0);
	return r;
}

static void futex_remap_prefault(mm_struct*mm,uintn_t address,void*data){
	futex_remap_state*state=data;
	if(mm!=state->mm||address!=state->address||futex_remap(state))
		state->remap_failed=true;
	else state->remaps++;
}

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
	mm_activate(current->mm);
	state->result=(int)syscall_dispatch(SYS_futex,state->address,FUTEX_WAIT,
		0,state->timeout,0,0);
	current->mm=NULL;
	mm_deactivate();
	mm_unref(state->mm);
	return 0;
}

static int futex_remap_futex_worker(void*argument){
	futex_remap_state*state=argument;
	task*current=task_current();
	if(!current)return EINVAL;
	current->mm=mm_ref(state->mm);
	mm_activate(current->mm);
	for(unsigned i=0;i<FUTEX_REMAP_ITERATIONS;i++){
		if(futex_remap(state))break;
		int r=(int)syscall_dispatch(SYS_futex,state->address,FUTEX_WAIT,1,0,0,0);
		if(r!=-EAGAIN)break;
		state->iterations++;
	}
	current->mm=NULL;
	mm_deactivate();
	mm_unref(state->mm);
	return state->iterations==FUTEX_REMAP_ITERATIONS?0:EIO;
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
	uintn_t irq_flags=spinlock_lock_irqsave(&signals->lock);
	signals->pending|=sigmask(SIGUSR1);
	spinlock_unlock_irqrestore(&signals->lock,irq_flags);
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
	task*futex_worker;
	int code=-1,joined;
	bool futex_started=false;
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
	state.mm->futex_test_prefault=futex_remap_prefault;
	state.mm->futex_test_data=&state;
	futex_worker=task_create_kernel_ex("futex-remap-wait",futex_remap_futex_worker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!futex_worker||task_start(futex_worker)!=0)goto fail;
	futex_started=true;
	joined=task_join(futex_worker,&code);
	bool complete=joined==0&&code==0&&!state.remap_failed&&
		state.remaps==FUTEX_REMAP_ITERATIONS;
	check(complete,"all 2000 futex remap races complete after prefault and before bucket locking");
	check(state.reads==2*FUTEX_REMAP_ITERATIONS,"every remapped futex word is faulted again outside the bucket lock");
	check(state.atomic_reads==0,"no futex file read runs while the bucket lock is held");
	file_unref(state.backing);
	mm_unref(state.mm);
	return complete&&state.reads==2*FUTEX_REMAP_ITERATIONS&&state.atomic_reads==0?0:EIO;
fail:
	if(futex_started){
		signal_send(futex_worker,SIGKILL,SI_KERNEL,0);
		(void)task_join(futex_worker,&code);
	}else if(futex_worker)task_free(futex_worker);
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
