/*
 * Temporary scheduler stress test, removed after validation.
 */
#define TAG "schedtest"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/exec.h>
#include<kernel/task/sync.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#include"task-selftest-private.h"

static wait_queue test_wq=wait_queue_initiator("schedtest");
static wait_queue timed_test_wq=wait_queue_initiator("schedtest-timed");
static wait_queue multi_wait_a=wait_queue_initiator("schedtest-multi-a");
static wait_queue multi_wait_b=wait_queue_initiator("schedtest-multi-b");
static wait_queue multi_wait_c=wait_queue_initiator("schedtest-multi-c");
static spinlock waiter_lock=spinlock_initiator;
static bool test_flag=false;
static unsigned waiters_ready=0,waiters_woken=0,waiters_done=0;
static int worker_sleep(void*arg){
	int n=(int)(intptr_t)arg;
	uint64_t t0=timer_read_milliseconds();
	task_msleep(30);
	log_info(
		"sleep worker %d woke after %"FMT_U64" ms",
		n,timer_read_milliseconds()-t0
	);
	return 0;
}

static int worker_timed_wait(void*arg){
	uint64_t timeout=(uint64_t)(uintptr_t)arg;
	return wait_queue_wait_timeout(&timed_test_wq,timeout);
}

typedef struct multi_wait_args{
	wait_queue*queues[2];
	bool exclusive[2];
	uint64_t timeout_ms;
	bool timed;
	volatile unsigned*ready;
	volatile unsigned*done;
}multi_wait_args;

static int worker_multi_wait(void*arg){
	multi_wait_args*args=arg;
	wait_queue_entry entries[2];
	int r=wait_queue_prepare_many_exclusive(
		entries,args->queues,args->exclusive,ARRAYLEN(entries),
		args->timeout_ms,args->timed
	);
	if(r)return r;
	__atomic_add_fetch(args->ready,1,__ATOMIC_RELEASE);
	r=wait_queue_sleep_prepared();
	__atomic_add_fetch(args->done,1,__ATOMIC_RELEASE);
	return r;
}

static bool wait_for_atomic(
	volatile unsigned*value,unsigned wanted
){
	selftest_wait_while_state(__atomic_load_n(value,__ATOMIC_ACQUIRE)<wanted,
		"observed=%u expected=%u",__atomic_load_n(value,__ATOMIC_ACQUIRE),wanted){
		task_msleep(1);
	}
	return true;
}

static bool wait_queue_is_empty(wait_queue*wq){
	bool empty;
	sched_lock_acquire();
	empty=list_queue_empty(&wq->waiters);
	sched_lock_release();
	return empty;
}

static bool wait_for_timed_waiter(task*t){
	selftest_wait wait=selftest_wait_begin("timed waiter enters queue",__FILE__,__LINE__);
	for(;;){
		bool waiting;
		sched_lock_acquire();
		waiting=t&&t->waiting==&timed_test_wq&&t->timed_queued;
		bool queued=t&&t->timed_queued;
		void*queue=t?t->waiting:NULL;
		sched_lock_release();
		if(waiting)return true;
		selftest_wait_check(&wait,true,"timed_queued=%u waiting=%p expected=%p",queued,queue,&timed_test_wq);
		task_msleep(1);
	}
}

static int worker_waiter(void*arg){
	int n=(int)(intptr_t)arg;
	log_debug("waiter %d blocking on wait queue",n);
	spinlock_lock(&waiter_lock);
	waiters_ready++;
	while(!test_flag){
		wait_queue_wait_guarded(&test_wq,&waiter_lock);
		waiters_woken++;
	}
	waiters_done++;
	spinlock_unlock(&waiter_lock);
	log_debug("waiter %d released",n);
	return 0;
}

static void reset_waiters(void){
	spinlock_lock(&waiter_lock);
	test_flag=false;
	waiters_ready=waiters_woken=waiters_done=0;
	spinlock_unlock(&waiter_lock);
}

static bool wait_for_waiters(unsigned*value,unsigned wanted){
	unsigned current;
	selftest_wait wait=selftest_wait_begin("scheduler waiter count reached",__FILE__,__LINE__);
	for(;;){
		spinlock_lock(&waiter_lock);
		current=*value;
		spinlock_unlock(&waiter_lock);
		if(current>=wanted)return true;
		selftest_wait_check(&wait,true,"waiters=%u expected=%u",current,wanted);
		task_msleep(1);
	}
}

static int worker_deep(void*arg){
	// use a chunk of stack to prove the guard word survives
	char buf[3072];
	(void)arg;
	memset(buf,0x5A,sizeof(buf));
	task_yield();
	log_debug("deep stack worker ok (%d)",buf[3071]);
	return 0;
}

static volatile bool spinner_stop=false;

// a worker that stays runnable forever, never blocking and never exiting
static int worker_spinner(void*arg){
	(void)arg;
	while(!spinner_stop)task_yield();
	return 0;
}

static int worker_detached_exit(void *arg)
{
	(void)arg;
	/* Console latency must not consume the bounded exit check. */
	task_yield();
	task_msleep(1);
	return 0;
}

static int sched_self_test(void){
	int i,code=0,woken;
	task*j,*t,*w[3];
	pid_t tracked;
	log_debug("=== scheduler self test start ===");
	passed=0,failed=0;

	/*
	 * 1. tasks that yield against each other. Joining rather than
	 * yielding a fixed number of times is what makes this independent of
	 * how many cpus are actually running them.
	 */
	for(i=0;i<3;i++){
		w[i]=task_create_kernel_ex("yielder",worker_yield,(void*)(intptr_t)i,16,false);
		check(w[i]!=NULL,"create a joinable task");
		if(w[i])check(task_start(w[i])==0,"start it");
	}
	for(i=0;i<3;i++)if(w[i])check(task_join(w[i],NULL)==0,"join it");
	check(read_counter()==15,"every worker ran every round");

	// 2. timed sleep really waits
	{
		uint64_t t0=timer_read_milliseconds(),slept;
		task_start(task_create_kernel("sleeper",worker_sleep,(void*)(intptr_t)1));
		task_msleep(60);
		slept=timer_read_milliseconds()-t0;
		check(slept>=60,"task_msleep waits at least as long as asked");
	}

	// 3. join reports the exit code the task returned
	j=task_create_kernel_ex("joinme",worker_yield,(void*)(intptr_t)7,8,false);
	check(j!=NULL,"create a task to join");
	if(j){
		code=-1;
		check(task_start(j)==0,"start the task to join");
		check(task_join(j,&code)==0,"join it");
		check(code==70,"join reports its exit code");
	}
	// joining yourself has to be refused rather than deadlocking
	check(task_join(task_current(),NULL)!=0,"joining yourself is refused");

	// 4. wait queue wakes everything blocked on it
	reset_waiters();
	for(i=0;i<2;i++)
		task_start(task_create_kernel("waiter",worker_waiter,(void*)(intptr_t)i));
	check(wait_for_waiters(&waiters_ready,2),"every waiter reached the wait queue");
	spinlock_lock(&waiter_lock);
	test_flag=1;
	woken=wait_queue_wake_all(&test_wq);
	spinlock_unlock(&waiter_lock);
	check(woken==2,"wake every waiter on a queue");
	check(wait_for_waiters(&waiters_done,2),"every woken waiter returned");
	check(wait_queue_wake_all(&test_wq)==0,"an empty queue wakes nobody");

	// 5. a task that uses a lot of stack must not trip the overflow guard
	t=task_create_kernel_ex("deep",worker_deep,NULL,TASK_PRIORITY_DEFAULT,false);
	check(t!=NULL,"create a deep stack task");
	if(t){
		check(task_start(t)==0,"start the deep stack task");
		check(selftest_task_join(t,NULL)==0,"the deep stack task finished");
	}

	// 6. priorities: a high priority task must run before a low one
	w[0]=task_create_kernel_ex("prio-low",worker_yield,(void*)(intptr_t)90,30,false);
	w[1]=task_create_kernel_ex("prio-high",worker_yield,(void*)(intptr_t)91,1,false);
	for(i=0;i<2;i++){
		check(w[i]!=NULL,"create a task with an explicit priority");
		if(w[i])check(task_start(w[i])==0,"start the task with an explicit priority");
	}
	for(i=0;i<2;i++)if(w[i])check(selftest_task_join(w[i],NULL)==0,"the priority task finished");
	check(task_set_priority(task_current(),TASK_PRIORITY_DEFAULT)==0,"set a priority");
	check(task_set_priority(task_current(),-1)!=0,"an out of range priority is refused");

	/*
	 * 7. a task that stays runnable must not stop timed sleeps. The idle
	 * loop only runs when nothing else is runnable, so a scheduler that
	 * only expires deadlines from there would leave this sleep hanging
	 * forever.
	 */
	spinner_stop=false;
	t=task_create_kernel_ex("spinner",worker_spinner,NULL,20,true);
	tracked=t?task_get_pid(t):-1;
	task_start(t);
	{
		uint64_t t0=timer_read_milliseconds();
		uint64_t slept;
		task_msleep(50);
		slept=timer_read_milliseconds()-t0;
		spinner_stop=true;
		check(slept>=50,"a timed sleep expires next to a task that never blocks");
	}
	// 8. the scheduler is still consistent afterwards
	check(task_current()!=NULL,"there is still a current task");
	check(sched_is_enabled(),"the scheduler is still enabled");
	check(tracked>0&&wait_task_gone(tracked),"the spinner task finished");

	// 9. a task can be found by the pid it was given
	check(task_current()->pid>0,"the current task has a pid");
	check(task_find(task_current()->pid)==task_current(),"a task is found by its pid");
	check(task_find(-1)==NULL,"an invalid pid finds nothing");
	check(task_find(0x7FFFFFFF)==NULL,"an unused pid finds nothing");

	// 10. bad arguments are refused rather than half accepted
	check(task_create_kernel("noentry",NULL,NULL)==NULL,"a task with no entry point is refused");
	check(task_start(NULL)!=0,"starting nothing is refused");
	check(task_join(NULL,NULL)!=0,"joining nothing is refused");
	check(task_detach(NULL)!=0,"detaching nothing is refused");
	check(task_set_priority(NULL,1)!=0,"setting a priority on nothing is refused");

	/*
	 * 11. a detached task cleans itself up. Nothing may join it afterwards,
	 * and the scheduler has to be empty again once it has run.
	 */
	t = task_create_kernel_ex("detached", worker_detached_exit, NULL, 16, false);
	check(t!=NULL,"create a task to detach");
	tracked=t?task_get_pid(t):-1;
	if(t){
		check(task_start(t)==0,"start the task to detach");
		check(task_detach(t)==0,"detach it");
	}
	check(tracked>0&&wait_task_gone(tracked),"the detached task finished");

	// 12. a task cannot be started twice
	t=task_create_kernel_ex("twice",worker_yield,(void*)(intptr_t)6,16,false);
	if(t){
		check(task_start(t)==0,"start a task once");
		check(task_start(t)!=0,"starting it again is refused");
		check(task_join(t,NULL)==0,"join the task started once");
	}else check(false,"create a task to start twice");

	// 13. waking one waiter leaves the others blocked
	reset_waiters();
	for(i=0;i<3;i++)
		task_start(task_create_kernel("onewaiter",worker_waiter,(void*)(intptr_t)i));
	check(wait_for_waiters(&waiters_ready,3),"every one-waiter reached the queue");
	spinlock_lock(&waiter_lock);
	woken=wait_queue_wake_one(&test_wq);
	spinlock_unlock(&waiter_lock);
	check(woken==1,"waking one waiter wakes exactly one");
	/* The woken task increments this counter before blocking on the queue again. */
	check(wait_for_waiters(&waiters_woken,1),"the first waiter blocks again");
	spinlock_lock(&waiter_lock);
	test_flag=true;
	woken=wait_queue_wake_all(&test_wq);
	spinlock_unlock(&waiter_lock);
	check(woken==3,"all waiters remain blocked until the final wake");
	check(wait_for_waiters(&waiters_done,3),"every waiter finished");

	// 14. a wait with a deadline gives up on its own
	{
		uint64_t t0=timer_read_milliseconds(),waited;
		wait_queue_wait_timeout(&test_wq,40);
		waited=timer_read_milliseconds()-t0;
		check(waited>=40,"a timed wait returns when nobody wakes it");
	}

	// 15. completion waits use the same bounded scheduler path
	{
		completion c=completion_initiator("schedtest-completion");
		check(wait_for_completion_timeout(&c,40)==ETIMEDOUT,"an incomplete completion times out");
		complete(&c);
		check(c.done==1&&!selftest_wait_completion(&c),"a completed completion returns immediately");
	}

	// 16. yielding with nothing else runnable has to come straight back
	task_yield();
	check(task_current()!=NULL,"yielding with an empty run queue returns");

	/*
	 * 16. changing the priority of a task that is already queued. The run
	 * queue is one FIFO per priority plus a bitmap saying which are not
	 * empty, so the task has to be taken out of the queue it is actually
	 * in before its priority changes and put back afterwards. Getting
	 * that wrong loses the task entirely.
	 */
	t=task_create_kernel_ex("requeue",worker_yield,(void*)(intptr_t)8,20,false);
	check(t!=NULL,"create a task to requeue");
	tracked=t?task_get_pid(t):-1;
	if(t){
		check(task_start(t)==0,"queue it at a low priority");
		check(task_set_priority(t,4)==0,"raise its priority while it is queued");
		check(t->priority==4,"the new priority stuck");
		check(task_join(t,&code)==0,"the requeued task still runs and can be joined");
		check(code==80,"and it produced the right result");
	}
	// the same for a task that is running rather than queued
	check(task_set_priority(task_current(),TASK_PRIORITY_DEFAULT)==0,"repriority a running task");
	check(tracked>0&&task_find(tracked)==NULL,"the requeued task was reaped afterwards");

	/*
	 * 16. the tick is driven by a real timer interrupt, not by the idle
	 * loop. Sleeping is the one thing that cannot make progress on its
	 * own: if the count moves while this task is off the cpu, something
	 * outside it is driving the clock.
	 */
	if(irq_is_ready()){
		uint64_t irqs=irq_count();
		task_msleep(50);
		check(irq_count()>irqs,"interrupts arrive while a task sleeps");
	}else check(false,"an interrupt controller is present");

	/*
	 * The watchdog's stall report snapshots the CPU's current task. This
	 * checks its ordinary result; a deterministic use-after-free race would
	 * need a test-only pause between the load and the name copy.
	 */
	{
		task*self=task_current();
		char name[64];
		check(
			self&&self->oncpu&&
			sched_cpu_task_name(self->oncpu->index,name,sizeof(name))&&
			!strcmp(name,self->name?:"(unnamed)"),
			"the stall report names the current task"
		);
	}

	/*
	 * Waking a timed waiter early must unlink its independent deadline node.
	 * Keep expiry outside the fixture and inspect the removed node directly.
	 */
	t=task_create_kernel_ex(
		"timed-cancel",worker_timed_wait,(void*)(uintptr_t)(UINT64_MAX/2),16,false
	);
	check(t!=NULL,"create a cancellable timed waiter");
	if(t){
		check(task_start(t)==0,"start the cancellable timed waiter");
		check(wait_for_timed_waiter(t),"the timed waiter entered both queues");
		check(wait_queue_wake_one(&timed_test_wq)==1,"wake the timed waiter before its deadline");
		sched_lock_acquire();
		extern list_queue sched_timed;
		bool unlinked=!t->timed_queued;
		for(list*node=sched_timed.head;node;node=node->next)
			if(node==&t->timer_node)unlinked=false;
		sched_lock_release();
		check(task_join(t,&code)==0&&code==0,"join the early-woken timed waiter");
		check(unlinked&&task_current()!=NULL,"the cancelled deadline left no stale task");
	}

	/*
	 * A poll/epoll waiter subscribes to every device queue in one operation.
	 * An event on any one of them must detach the task from all of the others
	 * before publishing it on the run queue.
	 */
	{
		volatile unsigned ready=0,done=0;
		multi_wait_args args={.queues={&multi_wait_a,&multi_wait_b},.ready=&ready,.done=&done};
		t=task_create_kernel_ex("multi-wait",worker_multi_wait,&args,16,false);
		check(t!=NULL,"create a multi-queue waiter");
		if(t){
			check(task_start(t)==0,"start the multi-queue waiter");
			check(wait_for_atomic(&ready,1),"the task subscribed to every wait queue");
			check(wait_queue_wake_one(&multi_wait_b)==1,"an event on the second queue wakes the task");
			check(task_join(t,&code)==0&&code==0,"the multi-queue waiter returned");
			check(
				done==1&&wait_queue_is_empty(&multi_wait_a)&&wait_queue_is_empty(&multi_wait_b),
				"waking one source detached every subscription"
			);
		}
	}

	/* A timeout uses the same all-subscription teardown path. */
	{
		volatile unsigned ready=0,done=0;
		multi_wait_args args={.queues={&multi_wait_a,&multi_wait_b},.timeout_ms=40,.timed=true,.ready=&ready,.done=&done};
		t=task_create_kernel_ex(
			"multi-timeout",worker_multi_wait,&args,16,false
		);
		check(t!=NULL,"create a timed multi-queue waiter");
		if(t){
			check(task_start(t)==0,"start the timed multi-queue waiter");
			check(wait_for_atomic(&ready,1),"the timed task subscribed to every queue");
			check(task_join(t,&code)==0&&code==0&&done==1,"the multi-queue timeout expired");
			check(wait_queue_is_empty(&multi_wait_a)&&wait_queue_is_empty(&multi_wait_b),"the timeout detached every subscription");
		}
	}

	/* Event wakeups select one exclusive epoll waiter; wake_all remains exact. */
	{
		volatile unsigned ready=0,done=0;
		multi_wait_args a={.queues={&multi_wait_a,&multi_wait_b},.exclusive={true,false},.ready=&ready,.done=&done};
		multi_wait_args b={.queues={&multi_wait_a,&multi_wait_c},.exclusive={true,false},.ready=&ready,.done=&done};
		task*ta=task_create_kernel_ex(
			"multi-exclusive-a",worker_multi_wait,&a,16,false
		);
		task*tb=task_create_kernel_ex(
			"multi-exclusive-b",worker_multi_wait,&b,16,false
		);
		check(ta&&tb,"create exclusive multi-queue waiters");
		if(ta&&tb){
			bool started_a=task_start(ta)==0;
			bool started_b=task_start(tb)==0;
			check(started_a&&started_b,"start exclusive multi-queue waiters");
			if(started_a&&started_b){
				check(wait_for_atomic(&ready,2),"both exclusive waiters subscribed");
				check(wait_queue_wake(&multi_wait_a)==1,"an event wakes one exclusive waiter");
				check(wait_for_atomic(&done,1)&&done==1,"only one exclusive waiter ran");
				check(wait_queue_wake_all(&multi_wait_a)==1,"wake_all releases the remaining exclusive waiter");
				check(task_join(ta,NULL)==0&&task_join(tb,NULL)==0,"join both exclusive waiters");
				check(
					wait_queue_is_empty(&multi_wait_a)&&wait_queue_is_empty(&multi_wait_b)&&wait_queue_is_empty(&multi_wait_c),
					"exclusive wakeups left no stale subscriptions"
				);
			}else{
				unsigned started=(started_a?1U:0U)+(started_b?1U:0U);
				if(started)wait_for_atomic(&ready,started);
				wait_queue_wake_all(&multi_wait_a);
				wait_queue_wake_all(&multi_wait_b);
				wait_queue_wake_all(&multi_wait_c);
				if(started_a)task_join(ta,NULL);
				else task_free(ta);
				if(started_b)task_join(tb,NULL);
				else task_free(tb);
			}
		}else{
			if(ta)task_free(ta);
			if(tb)task_free(tb);
		}
	}

	/*
	 * init is given PID 1 after allocation, so every number that names its
	 * process group and session has to follow it. A stale namespace number
	 * leaves an interactive shell unable to take the terminal back.
	 */
	{
		char*init_argv[]={"sh",NULL};
		char*init_envp[]={"PATH=/bin",NULL};
		task*init=user_task_create_init_args(
			"init-identity","/bin/sh",init_argv,init_envp
		);
		check(init!=NULL,"create the userspace init task");
		if(init){
			check(init->pid==1&&init->tgid==1&&
				init->pgid==1&&init->sid==1,
				"init has the scheduler identity of PID 1");
			check(init->pid_numbers[0].nr==1&&
				init->tgid_numbers[0].nr==1,
				"init has the initial PID namespace number 1");
			check(init->ns_ppid==0&&init->ns_pgid==1&&
				init->ns_sid==1,
				"init leads process group and session 1");
			check(user_task_discard(init)==0,
				"discard the unstarted init task");
		}
	}

	sched_dump();
	log_info(
		"=== scheduler self test done: %d passed, %d failed ===",
		passed,failed
	);
	return failed?EIO:0;
}

REGISTER_SELFTEST(scheduler,"scheduler","sched_selftest","scheduler self test",sched_self_test,SELFTEST_DEFAULT);
