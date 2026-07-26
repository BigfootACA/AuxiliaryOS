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

static wait_queue test_wq=wait_queue_initiator("schedtest");
static volatile int test_flag=0;
static volatile int counter=0;

static int worker_yield(void*arg){
	int n=(int)(intptr_t)arg;
	for(int i=0;i<5;i++){
		counter++;
		log_info("yield worker %d round %d counter %d",n,i,counter);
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

void sched_self_test(void){
	int code=0;
	task*j,*t;
	log_info("=== scheduler self test start ===");

	// 1. plain detached tasks that yield against each other
	for(int i=0;i<3;i++)
		task_start(task_create_kernel("yielder",worker_yield,(void*)(intptr_t)i));
	for(int i=0;i<12;i++)task_yield();
	log_info("test 1: counter reached %d (expect 15)",counter);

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
	for(int i=0;i<2;i++)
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

	sched_dump();
	log_info("=== scheduler self test done ===");
}
