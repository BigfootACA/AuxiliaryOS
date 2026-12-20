/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A shared futex wait must re-read its key after faulting in the word. */
#define TAG "futex-shared-remap"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/signal.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_ADDRESS 0x3c500000U
#define FUTEX_TIMEOUT 0x3c501000U

typedef struct futex_shared_remap{
	mm_struct*mm;
	file*first,*second;
	uintn_t address,timeout;
	unsigned int remaps;
	bool remap_failed;
	int wait_result,wake_result;
}futex_shared_remap;

static void futex_shared_remap_hook(mm_struct*mm,uintn_t address,void*data){
	futex_shared_remap*state=data;
	if(mm!=state->mm||address!=state->address)return;
	if(mm_unmap_area(mm,address,PAGE_SIZE)||
		mm_map_area(mm,address,PAGE_SIZE,VM_READ,VM_SHARED,state->second,0)){
		state->remap_failed=true;
		return;
	}
	__atomic_add_fetch(&state->remaps,1,__ATOMIC_RELAXED);
}

static int futex_shared_waiter(void*data){
	futex_shared_remap*state=data;
	task*current=task_current();
	if(!current||!state->mm)return EINVAL;
	current->mm=mm_ref(state->mm);
	if(!current->mm)return ENOMEM;
	state->wait_result=(int)syscall_dispatch(
		SYS_futex,state->address,FUTEX_WAIT,0,state->timeout,0,0
	);
	current->mm=NULL;
	mm_unref(state->mm);
	return 0;
}

static int futex_shared_waker(void*data){
	futex_shared_remap*state=data;
	task*current=task_current();
	mm_struct*saved;
	if(!current||!state->mm)return EINVAL;
	saved=current->mm;
	current->mm=mm_ref(state->mm);
	if(!current->mm){
		current->mm=saved;
		return ENOMEM;
	}
	state->wake_result=(int)syscall_dispatch(
		SYS_futex,state->address,FUTEX_WAKE,1,0,0,0
	);
	current->mm=saved;
	mm_unref(state->mm);
	return 0;
}

static bool futex_shared_waiting(task*t){
	uint64_t deadline=timer_read_milliseconds()+1000;
	for(;;){
		bool waiting,ended;
		sched_lock_acquire();
		waiting=t->state==TASK_SLEEP&&t->waiting&&t->waiting->name&&
			!strcmp(t->waiting->name,"futex");
		ended=t->state==TASK_ZOMBIE||t->state==TASK_DEAD;
		sched_lock_release();
		if(waiting||ended)return waiting;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static int futex_shared_remap_selftest(void){
	futex_shared_remap state={0};
	struct{
		intn_t seconds;
		intn_t nanoseconds;
	}timeout={0,100000000};
	task*waiter=NULL,*waker=NULL;
	int32_t stale=1,zero=0;
	int code,result=EIO,r;
	bool waiter_started=false,waker_started=false;
	r=shmem_file_create("futex-shared-a",PAGE_SIZE,FILE_READ|FILE_WRITE,
		&state.first);
	if(!r)r=shmem_file_create("futex-shared-b",PAGE_SIZE,FILE_READ|FILE_WRITE,
		&state.second);
	if(!r){
		state.mm=mm_new();
		result=state.mm?0:ENOMEM;
	}else result=r;
	if(result)goto out;
	state.address=FUTEX_ADDRESS;
	state.timeout=FUTEX_TIMEOUT;
	if(file_pwrite(state.first,0,&stale,sizeof(stale))||
		file_pwrite(state.second,0,&zero,sizeof(zero))||
		mm_map_area(state.mm,state.address,PAGE_SIZE,VM_READ,VM_SHARED,
			state.first,0)||
		mm_map_area(state.mm,state.timeout,PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0)||
		mm_copy_to_user(state.mm,state.timeout,&timeout,sizeof(timeout))){
		log_error("FAIL: cannot prepare the shared futex remap fixture");
		goto out;
	}
	state.mm->futex_test_prefault=futex_shared_remap_hook;
	state.mm->futex_test_data=&state;
	waiter=task_create_kernel_ex("futex-shared-wait",futex_shared_waiter,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!waiter||task_start(waiter)){
		log_error("FAIL: cannot start the shared futex waiter");
		goto out;
	}
	waiter_started=true;
	if(!futex_shared_waiting(waiter)){
		log_error("FAIL: shared futex waiter never queued");
		goto out;
	}
	waker=task_create_kernel_ex("futex-shared-wake",futex_shared_waker,
		&state,TASK_PRIORITY_DEFAULT,false);
	if(!waker||task_start(waker)){
		log_error("FAIL: cannot start the shared futex waker");
		goto out;
	}
	waker_started=true;
	(void)selftest_task_join(waker,&code);
	waker_started=false;
	waker=NULL;
	if(!futex_shared_waiting(waiter))signal_send(waiter,SIGKILL,SI_KERNEL,0);
	(void)selftest_task_join(waiter,&code);
	waiter_started=false;
	waiter=NULL;
	if(state.remap_failed||state.remaps!=1)
		log_error("FAIL: shared futex fixture did not remap the word");
	if(state.wake_result!=1)
		log_error("FAIL: wake did not find the replacement shared key");
	if(state.wait_result!=0)
		log_error("FAIL: remapped shared futex wait returned %d",
			state.wait_result);
	result=!state.remap_failed&&state.remaps==1&&state.wake_result==1&&
		state.wait_result==0?0:EIO;
out:
	if(waker_started){
		signal_send(waker,SIGKILL,SI_KERNEL,0);
		(void)selftest_task_join(waker,&code);
	}else if(waker)task_free(waker);
	if(waiter_started){
		signal_send(waiter,SIGKILL,SI_KERNEL,0);
		(void)selftest_task_join(waiter,&code);
	}else if(waiter)task_free(waiter);
	file_unref(state.first);
	file_unref(state.second);
	mm_unref(state.mm);
	return result;
}

REGISTER_DRIVER_SELFTEST(futex_shared_remap,"futex-shared-rekey",
	"shared futex wait rekeys after a post-fault remap",
	futex_shared_remap_selftest,SELFTEST_DEFAULT);
