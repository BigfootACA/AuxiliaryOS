/*
 * Temporary scheduler stress test, removed after validation.
 */
#define TAG "schedtest"
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/timer.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<platform.h>

static wait_queue test_wq=wait_queue_initiator("schedtest");
static volatile int test_flag=0;
static spinlock counter_lock=spinlock_initiator;
static int counter=0;

// the workers run on any cpu, so the counter needs a lock of its own
static int bump_counter(void){
	int v;
	spinlock_lock(&counter_lock);
	v=++counter;
	spinlock_unlock(&counter_lock);
	return v;
}

static int read_counter(void){
	int v;
	spinlock_lock(&counter_lock);
	v=counter;
	spinlock_unlock(&counter_lock);
	return v;
}

static int worker_yield(void*arg){
	int n=(int)(intptr_t)arg;
	for(int i=0;i<5;i++){
		log_info("yield worker %d round %d counter %d",n,i,bump_counter());
		task_yield();
	}
	return n*10;
}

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

static int worker_waiter(void*arg){
	int n=(int)(intptr_t)arg;
	log_info("waiter %d blocking on wait queue",n);
	while(!test_flag)wait_queue_wait(&test_wq);
	log_info("waiter %d released",n);
	return 0;
}

static int worker_deep(void*arg){
	// use a chunk of stack to prove the guard word survives
	char buf[3072];
	(void)arg;
	memset(buf,0x5A,sizeof(buf));
	task_yield();
	log_info("deep stack worker ok (%d)",buf[3071]);
	return 0;
}

static volatile bool spinner_stop=false;

// a worker that stays runnable forever, never blocking and never exiting
static int worker_spinner(void*arg){
	(void)arg;
	while(!spinner_stop)task_yield();
	return 0;
}

void sched_self_test(void){
	int i,code=0;
	task*j,*t,*w[3];
	log_info("=== scheduler self test start ===");

	/*
	 * 1. tasks that yield against each other. Joining rather than
	 * yielding a fixed number of times is what makes this independent of
	 * how many cpus are actually running them.
	 */
	for(i=0;i<3;i++){
		w[i]=task_create_kernel_ex("yielder",worker_yield,(void*)(intptr_t)i,16,false);
		task_start(w[i]);
	}
	for(i=0;i<3;i++)if(w[i])task_join(w[i],NULL);
	log_info("test 1: counter reached %d (expect 15)",read_counter());

	// 2. timed sleep
	task_start(task_create_kernel("sleeper",worker_sleep,(void*)(intptr_t)1));
	task_msleep(60);
	log_info("test 2: init task slept 60ms");

	// 3. join a non detached task
	j=task_create_kernel_ex("joinme",worker_yield,(void*)(intptr_t)7,8,false);
	task_start(j);
	if(task_join(j,&code)!=0)log_error("test 3: join failed: %s",strerr);
	else log_info("test 3: joined, exit code %d (expect 70)",code);

	// 4. wait queue
	for(i=0;i<2;i++)
		task_start(task_create_kernel("waiter",worker_waiter,(void*)(intptr_t)i));
	task_msleep(20);
	test_flag=1;
	log_info("test 4: waking %d waiters",wait_queue_wake_all(&test_wq));
	task_msleep(20);

	// 5. stack usage and the overflow guard
	t=task_create_kernel("deep",worker_deep,NULL);
	task_start(t);
	task_msleep(20);

	// 6. priorities: a high priority task must run before a low one
	task_start(task_create_kernel_ex("prio-low",worker_yield,(void*)(intptr_t)90,30,true));
	task_start(task_create_kernel_ex("prio-high",worker_yield,(void*)(intptr_t)91,1,true));
	task_msleep(40);

	/*
	 * 7. a task that stays runnable must not stop timed sleeps. The idle
	 * loop only runs when nothing else is runnable, so a scheduler that
	 * only expires deadlines from there would leave this sleep hanging
	 * forever.
	 */
	spinner_stop=false;
	t=task_create_kernel_ex("spinner",worker_spinner,NULL,20,true);
	task_start(t);
	{
		uint64_t t0=timer_read_milliseconds();
		uint64_t slept;
		task_msleep(50);
		slept=timer_read_milliseconds()-t0;
		spinner_stop=true;
		log_info("test 7: slept %"FMT_U64" ms next to a busy task (expect >=50)",slept);
		if(slept<50)log_error("test 7: FAILED, the sleep came back early");
	}
	task_msleep(20);

	sched_dump();
	log_info("=== scheduler self test done ===");
}
