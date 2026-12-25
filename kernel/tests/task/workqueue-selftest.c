/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Work queues and the waits they rest on: work run once however often it
 * is queued while pending, run again when queued while running, never on
 * two workers at once, flushed and cancelled while it waits or runs, and
 * from itself; delayed work run no sooner than asked, moved, flushed and
 * cancelled; an ordered queue keeping order; wait_event, and kthread_stop
 * ending a task that waits in one.
 */
#define TAG "workqueue-test"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include<kernel/task/workqueue.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

typedef struct counted{
	work_struct work;
	delayed_work delayed;
	unsigned runs;
	// how many run at once now, and at most
	unsigned inside,most_inside;
	// it queues itself again this many times
	unsigned again;
	// a delayed one arms itself again for this long at the end of every run, as a blinking LED does
	unsigned rearm_ms;
	bool hold,released;
	uint64_t ran_at;
	// it flushes, or cancels, itself while it runs
	bool flush_self,cancel_self;
	bool self_flush_returned;
	wait_queue ran;
}counted;

static void counted_body(counted*c,work_struct*w){
	unsigned inside=__atomic_add_fetch(&c->inside,1,__ATOMIC_ACQ_REL);
	if(inside>c->most_inside)c->most_inside=inside;
	// whoever waits for it to have started
	(void)wait_queue_wake_all(&c->ran);
	if(c->hold)(void)selftest_wait_event(&c->ran,__atomic_load_n(&c->released,__ATOMIC_ACQUIRE));
	c->ran_at=timer_read_milliseconds();
	// it would wait for itself: it does not, and says it did not wait
	if(c->flush_self)c->self_flush_returned=!flush_work(w);
	if(c->cancel_self)(void)cancel_work_sync(w);
	__atomic_sub_fetch(&c->inside,1,__ATOMIC_ACQ_REL);
	__atomic_add_fetch(&c->runs,1,__ATOMIC_ACQ_REL);
	if(c->again){
		c->again--;
		(void)queue_work(system_wq,w);
	}
	(void)wait_queue_wake_all(&c->ran);
}

static void counted_fn(work_struct*w){
	counted_body(container_of(w,counted,work),w);
}

static void counted_delayed_fn(work_struct*w){
	counted*c=container_of(to_delayed_work(w),counted,delayed);
	counted_body(c,w);
	if(c->rearm_ms)(void)schedule_delayed_work(to_delayed_work(w),c->rearm_ms);
}

static void counted_init(counted*c){
	*c=(counted){.ran=wait_queue_initiator("wq-test")};
	INIT_WORK(&c->work,counted_fn);
	INIT_DELAYED_WORK(&c->delayed,counted_delayed_fn);
}

static unsigned runs(counted*c){
	return __atomic_load_n(&c->runs,__ATOMIC_ACQUIRE);
}

typedef struct work_waiter{
	counted*held;
	workqueue*queue;
	bool delayed,flush,result,done;
}work_waiter;

static int work_waiter_main(void*arg){
	work_waiter*waiter=arg;
	if(waiter->queue)flush_workqueue(waiter->queue);
	else if(waiter->flush)waiter->result=flush_work(&waiter->held->work);
	else if(waiter->delayed)waiter->result=cancel_delayed_work_sync(&waiter->held->delayed);
	else waiter->result=cancel_work_sync(&waiter->held->work);
	__atomic_store_n(&waiter->done,true,__ATOMIC_RELEASE);
	return 0;
}

static task*start_waiter(work_waiter*waiter){
	task*thread=task_create_kernel_ex("workqueue-wait-test",work_waiter_main,waiter,TASK_PRIORITY_DEFAULT,false);
	if(!thread)return NULL;
	if(task_start(thread)){task_free(thread);return NULL;}
	selftest_wait_loop("workqueue waiter sleeps or exits"){
		sched_lock_acquire();
		bool blocked=thread->state==TASK_SLEEP;
		bool ended=thread->state==TASK_ZOMBIE;
		sched_lock_release();
		if(blocked||ended)break;
		task_msleep(1);
	}
	return thread;
}

static void release_counted(counted*c){
	__atomic_store_n(&c->released,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&c->ran);
}

static void test_basic(void){
	counted c,gate;
	workqueue*wq=alloc_ordered_workqueue("wq-pending-test",0);
	if(!check(wq!=NULL,"a queue holds the pending-work fixture"))return;
	counted_init(&gate);
	gate.hold=true;
	(void)queue_work(wq,&gate.work);
	(void)selftest_wait_event(&gate.ran,__atomic_load_n(&gate.inside,__ATOMIC_ACQUIRE)>0);
	counted_init(&c);
	c.hold=true;
	check(queue_work(wq,&c.work),"work is queued");
	check(!queue_work(wq,&c.work),"and not twice while it is pending");
	release_counted(&gate);
	(void)flush_work(&gate.work);
	(void)selftest_wait_event(&c.ran,__atomic_load_n(&c.inside,__ATOMIC_ACQUIRE)>0);
	work_waiter waiter={.held=&c,.flush=true};
	task*thread=start_waiter(&waiter);
	bool blocked=thread&&!__atomic_load_n(&waiter.done,__ATOMIC_ACQUIRE);
	release_counted(&c);
	if(thread)(void)selftest_task_join(thread,NULL);
	(void)flush_work(&c.work);
	check(blocked&&waiter.result&&runs(&c)==1,"a flush waits for it to have run, once");
	destroy_workqueue(wq);
	c.hold=false;
	check(!flush_work(&c.work),"and one with nothing pending does not wait");
	c.again=3;
	check(queue_work(system_wq,&c.work),"work that queues itself again while it runs");
	check(!selftest_wait_event(&c.ran,runs(&c)==5),"runs again after, each time");
	(void)flush_work(&c.work);
	check(c.most_inside==1,"and never on two workers at once");
	c.flush_self=true;
	bool queued=queue_work(system_wq,&c.work);
	(void)flush_work(&c.work);
	check(queued&&c.self_flush_returned&&runs(&c)==6,
		"a work that flushes itself is not waited for by itself");
	c.flush_self=false;
	c.cancel_self=true;
	queued=queue_work(system_wq,&c.work);
	(void)flush_work(&c.work);
	check(queued&&runs(&c)==7,"nor one that cancels itself");
}

static void test_cancel(void){
	counted c;
	counted_init(&c);
	c.hold=true;
	(void)queue_work(system_wq,&c.work);
	// until it has started to run
	(void)selftest_wait_event(&c.ran,__atomic_load_n(&c.inside,__ATOMIC_ACQUIRE)>0);
	work_waiter waiter={.held=&c};
	task*thread=start_waiter(&waiter);
	bool blocked=thread&&!__atomic_load_n(&waiter.done,__ATOMIC_ACQUIRE);
	release_counted(&c);
	if(thread)(void)selftest_task_join(thread,NULL);
	check(blocked&&!waiter.result&&runs(&c)==1,
		"cancelling running work waits for it to end");
	check(!work_pending(&c.work),"and leaves it idle");
	counted_init(&c);
	{
		workqueue*wq=alloc_ordered_workqueue("wq-cancel-test",0);
		if(!check(wq!=NULL,"a queue holds the cancellation fixture"))return;
		counted gate;
		counted_init(&gate);
		gate.hold=true;
		(void)queue_work(wq,&gate.work);
		(void)selftest_wait_event(&gate.ran,__atomic_load_n(&gate.inside,__ATOMIC_ACQUIRE)>0);
		(void)queue_work(wq,&c.work);
		check(cancel_work_sync(&c.work)&&!work_pending(&c.work),"pending work is taken off");
		release_counted(&gate);
		(void)flush_work(&gate.work);
		destroy_workqueue(wq);
		check(runs(&c)==0,"and never runs");
	}
}

static void test_delayed(void){
	counted c;
	uint64_t start;
	counted_init(&c);
	check(schedule_delayed_work(&c.delayed,UINT64_MAX/2),"delayed work is armed");
	check(!schedule_delayed_work(&c.delayed,10),"and not again while it waits");
	start=timer_read_milliseconds();
	(void)mod_delayed_work(system_wq,&c.delayed,150);
	check(!selftest_wait_event(&c.ran,runs(&c)==1)&&c.ran_at-start>=150,"it runs no sooner than asked");
	(void)schedule_delayed_work(&c.delayed,UINT64_MAX/2);
	uint64_t original=c.delayed.timer.due;
	check(mod_delayed_work(system_wq,&c.delayed,50),"a waiting one is moved");
	uint64_t moved=c.delayed.timer.due;
	check(!selftest_wait_event(&c.ran,runs(&c)==2)&&moved<original&&c.ran_at>=moved,"and runs at its new time");
	(void)schedule_delayed_work(&c.delayed,UINT64_MAX/2);
	check(flush_delayed_work(&c.delayed)&&runs(&c)==3,
		"a flush runs a waiting one at once");
	(void)schedule_delayed_work(&c.delayed,UINT64_MAX/2);
	check(cancel_delayed_work_sync(&c.delayed)&&!delayed_work_pending(&c.delayed),"a waiting one is cancelled");
	check(runs(&c)==3&&!c.delayed.timer.armed,"and never runs");
	(void)schedule_delayed_work(&c.delayed,0);
	check(!selftest_wait_event(&c.ran,runs(&c)==4),"no delay is at once");
	/*
	 * One that arms itself again at the end of each run, cancelled while it
	 * runs: the arming it does meanwhile is refused, so nothing is left to
	 * fire on what its owner frees next.
	 */
	counted_init(&c);
	c.hold=true;
	c.rearm_ms=50;
	(void)schedule_delayed_work(&c.delayed,0);
	(void)selftest_wait_event(&c.ran,__atomic_load_n(&c.inside,__ATOMIC_ACQUIRE)>0);
	work_waiter waiter={.held=&c,.delayed=true};
	task*thread=start_waiter(&waiter);
	bool blocked=thread&&!__atomic_load_n(&waiter.done,__ATOMIC_ACQUIRE);
	release_counted(&c);
	if(thread)(void)selftest_task_join(thread,NULL);
	check(!delayed_work_pending(&c.delayed),"one that arms itself as it runs is left unarmed by a cancel");
	check(blocked&&runs(&c)==1&&!c.delayed.timer.armed,"and runs no more");
}

static unsigned order[8],order_n;

typedef struct ordered_item{
	work_struct work;
	unsigned id;
}ordered_item;

static void ordered_fn(work_struct*w){
	ordered_item*item=container_of(w,ordered_item,work);
	// the later ones take less long, which would overtake on a queue of many workers
	task_msleep(8-item->id);
	order[order_n++]=item->id;
}

static void test_ordered(void){
	workqueue*wq=alloc_ordered_workqueue("wq-test",0);
	static ordered_item items[8];
	bool in_order=true;
	if(!check(wq!=NULL,"an ordered queue is made"))return;
	order_n=0;
	for(unsigned i=0;i<8;i++){
		items[i].id=i;
		INIT_WORK(&items[i].work,ordered_fn);
		(void)queue_work(wq,&items[i].work);
	}
	flush_workqueue(wq);
	for(unsigned i=0;i<8;i++)in_order&=order[i]==i;
	check(order_n==8&&in_order,"it runs them one at a time, in turn");
	destroy_workqueue(wq);
}

/*
 * A flush waits for what was there when it began: one listed after it
 * that finishes first, on another worker, does not let it go early.
 */
static void test_flush_queue(void){
	workqueue*wq=alloc_workqueue("wq-flush",0,2);
	counted slow,quick;
	if(!check(wq!=NULL,"a queue of two workers is made"))return;
	counted_init(&slow);
	counted_init(&quick);
	slow.hold=true;
	(void)queue_work(wq,&slow.work);
	(void)selftest_wait_event(&slow.ran,__atomic_load_n(&slow.inside,__ATOMIC_ACQUIRE)>0);
	work_waiter waiter={.held=&slow,.queue=wq};
	task*thread=start_waiter(&waiter);
	(void)queue_work(wq,&quick.work);
	(void)selftest_wait_event(&quick.ran,runs(&quick)==1);
	bool blocked=thread&&!__atomic_load_n(&waiter.done,__ATOMIC_ACQUIRE);
	release_counted(&slow);
	if(thread)(void)selftest_task_join(thread,NULL);
	check(blocked&&runs(&slow)==1&&runs(&quick)==1,
		"a flush waits for what ran when it began, not for one listed after that ends first");
	(void)flush_delayed_work(&quick.delayed);
	destroy_workqueue(wq);
}

static wait_queue stop_wait=wait_queue_initiator("wq-test-stop");
static volatile bool never;

static int stopped_main(void*arg){
	(void)arg;
	// woken only by kthread_stop
	(void)selftest_wait_event(&stop_wait,never||kthread_should_stop());
	return 7;
}

static void test_wait_event(void){
	task*t;
	uint64_t start=timer_read_milliseconds();
	check(wait_event_timeout(&stop_wait,never,100)==ETIMEDOUT&&
		timer_read_milliseconds()-start>=100,
		"wait_event_timeout ends at its time");
	check(!wait_event_timeout(&stop_wait,true,100),"and at once on what is true already");
	completion done;
	completion_init(&done,"wq-test-done");
	start=timer_read_milliseconds();
	check(wait_event_uninterruptible_timeout(&stop_wait,never,50)==ETIMEDOUT&&
		wait_for_completion_uninterruptible_timeout(&done,50)==ETIMEDOUT&&
		timer_read_milliseconds()-start>=100,
		"the uninterruptible waits end at their times");
	complete(&done);
	check(!wait_event_uninterruptible(&stop_wait,true)&&
		!wait_for_completion_uninterruptible_timeout(&done,50),
		"and at once on what is true already");
	t=task_create_kernel_ex("wq-test-stop",stopped_main,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!check(t&&!task_start(t),"a task waiting in wait_event"))return;
	bool waiting=false;
	selftest_wait_loop("stopped kthread enters stop_wait or exits"){
		sched_lock_acquire();
		waiting=t->state==TASK_SLEEP&&t->waiting==&stop_wait;
		bool ended=t->state==TASK_ZOMBIE;
		sched_lock_release();
		if(waiting||ended)break;
		task_msleep(1);
	}
	check(waiting,"the stopped task has reached its wait queue");
	check(kthread_stop(t)==7,"kthread_stop ends it and has its exit code");
}

static void log_a_line(void){
	log_info("logged with the subscribers locked");
}

/*
 * With someone listening to the log's state, a line logged looks at the
 * subscribers and queues work, under whatever lock it was logged.
 */
static void test_logged_under_lock(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	counted c;
	struct ipcbus_recv_ent ent;
	size_t count=0;
	int r=ipcbus_kconn_create(65536,&conn);
	if(!r)r=ipcbus_kconn_watch(conn,"/kernel/log","State",1,&sub);
	if(check(!r,"the log's state has a listener")){
		// what it is as the watch starts, not a change
		while(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&count)&&count);
		selftest_watchdog_arm(selftest_wait_budget());
		sched_lock_acquire();
		log_info("logged under sched_lock with a listener");
		sched_lock_release();
		check(true,"a line logged under sched_lock with a listener returns");
		counted_init(&c);
		c.flush_self=true;
		(void)queue_work(system_wq,&c.work);
		check(!selftest_wait_event(&c.ran,runs(&c)==1)&&c.self_flush_returned,
			"so does the one that says work waits for itself");
		(void)flush_work(&c.work);
		check(!ipcbus_kconn_recv(conn,NULL,0,&ent,1,(int)selftest_wait_budget(),&count)&&count==1,
			"and the listener hears of them");
		log_test_state_locked(log_a_line);
		check(true,"a line logged by an interrupt over the subscribers' lock returns");
		selftest_watchdog_disarm();
	}
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
}

static int workqueue_selftest(void){
	passed=failed=0;
	test_basic();
	test_cancel();
	test_delayed();
	test_ordered();
	test_flush_queue();
	test_wait_event();
	test_logged_under_lock();
	log_info("workqueue self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(workqueue,"workqueue","Work queue self test",workqueue_selftest,SELFTEST_DEFAULT);
