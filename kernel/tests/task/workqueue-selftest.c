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
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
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
	unsigned sleep_ms;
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
	if(c->sleep_ms)task_msleep(c->sleep_ms);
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

static void test_basic(void){
	counted c;
	counted_init(&c);
	c.sleep_ms=50;
	check(queue_work(system_wq,&c.work),"work is queued");
	check(!queue_work(system_wq,&c.work),"and not twice while it is pending");
	check(flush_work(&c.work)&&runs(&c)==1,"a flush waits for it to have run, once");
	check(!flush_work(&c.work),"and one with nothing pending does not wait");
	c.again=3;
	check(queue_work(system_wq,&c.work),"work that queues itself again while it runs");
	check(!wait_event_timeout(&c.ran,runs(&c)==5,2000),"runs again after, each time");
	(void)flush_work(&c.work);
	check(c.most_inside==1,"and never on two workers at once");
	c.flush_self=true;
	check(queue_work(system_wq,&c.work)&&flush_work(&c.work)&&c.self_flush_returned,
		"a work that flushes itself is not waited for by itself");
	c.flush_self=false;
	c.cancel_self=true;
	check(queue_work(system_wq,&c.work)&&flush_work(&c.work)&&runs(&c)==7,"nor one that cancels itself");
}

static void test_cancel(void){
	counted c;
	uint64_t start;
	counted_init(&c);
	c.sleep_ms=200;
	(void)queue_work(system_wq,&c.work);
	// until it has started to run
	(void)wait_event_timeout(&c.ran,__atomic_load_n(&c.inside,__ATOMIC_ACQUIRE)>0,2000);
	start=timer_read_milliseconds();
	check(!cancel_work_sync(&c.work)&&runs(&c)==1&&timer_read_milliseconds()-start>=100,
		"cancelling running work waits for it to end");
	check(!work_pending(&c.work),"and leaves it idle");
	counted_init(&c);
	c.sleep_ms=100;
	{
		// every worker busy, so what is queued after waits on the list
		static counted busy[4];
		for(unsigned i=0;i<4;i++){
			counted_init(&busy[i]);
			busy[i].sleep_ms=300;
			(void)queue_work(system_wq,&busy[i].work);
		}
		(void)queue_work(system_wq,&c.work);
		check(cancel_work_sync(&c.work)&&!work_pending(&c.work),"pending work is taken off");
		for(unsigned i=0;i<4;i++)(void)flush_work(&busy[i].work);
		check(runs(&c)==0,"and never runs");
	}
}

static void test_delayed(void){
	counted c;
	uint64_t start;
	counted_init(&c);
	start=timer_read_milliseconds();
	check(schedule_delayed_work(&c.delayed,150),"delayed work is armed");
	check(!schedule_delayed_work(&c.delayed,10),"and not again while it waits");
	check(!wait_event_timeout(&c.ran,runs(&c)==1,2000)&&c.ran_at-start>=150,"it runs no sooner than asked");
	start=timer_read_milliseconds();
	(void)schedule_delayed_work(&c.delayed,1000);
	check(mod_delayed_work(system_wq,&c.delayed,50),"a waiting one is moved");
	check(!wait_event_timeout(&c.ran,runs(&c)==2,2000)&&c.ran_at-start<800,"and runs at its new time");
	(void)schedule_delayed_work(&c.delayed,5000);
	start=timer_read_milliseconds();
	check(flush_delayed_work(&c.delayed)&&runs(&c)==3&&timer_read_milliseconds()-start<2000,
		"a flush runs a waiting one at once");
	(void)schedule_delayed_work(&c.delayed,100);
	check(cancel_delayed_work_sync(&c.delayed)&&!delayed_work_pending(&c.delayed),"a waiting one is cancelled");
	task_msleep(200);
	check(runs(&c)==3,"and never runs");
	(void)schedule_delayed_work(&c.delayed,0);
	check(!wait_event_timeout(&c.ran,runs(&c)==4,2000),"no delay is at once");
	/*
	 * One that arms itself again at the end of each run, cancelled while it
	 * runs: the arming it does meanwhile is refused, so nothing is left to
	 * fire on what its owner frees next.
	 */
	counted_init(&c);
	c.sleep_ms=100;
	c.rearm_ms=50;
	(void)schedule_delayed_work(&c.delayed,0);
	(void)wait_event_timeout(&c.ran,__atomic_load_n(&c.inside,__ATOMIC_ACQUIRE)>0,2000);
	(void)cancel_delayed_work_sync(&c.delayed);
	check(!delayed_work_pending(&c.delayed),"one that arms itself as it runs is left unarmed by a cancel");
	task_msleep(200);
	check(runs(&c)==1,"and runs no more");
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
	uint64_t start;
	if(!check(wq!=NULL,"a queue of two workers is made"))return;
	counted_init(&slow);
	counted_init(&quick);
	slow.sleep_ms=300;
	(void)queue_work(wq,&slow.work);
	(void)wait_event_timeout(&slow.ran,__atomic_load_n(&slow.inside,__ATOMIC_ACQUIRE)>0,2000);
	(void)queue_delayed_work(wq,&quick.delayed,50);
	start=timer_read_milliseconds();
	flush_workqueue(wq);
	check(runs(&slow)==1&&timer_read_milliseconds()-start>=200,
		"a flush waits for what ran when it began, not for one listed after that ends first");
	(void)flush_delayed_work(&quick.delayed);
	destroy_workqueue(wq);
}

static wait_queue stop_wait=wait_queue_initiator("wq-test-stop");
static volatile bool never;

static int stopped_main(void*arg){
	(void)arg;
	// woken only by kthread_stop
	(void)wait_event(&stop_wait,never||kthread_should_stop());
	return 7;
}

static void test_wait_event(void){
	task*t;
	uint64_t start=timer_read_milliseconds();
	check(wait_event_timeout(&stop_wait,never,100)==ETIMEDOUT&&timer_read_milliseconds()-start>=100,
		"wait_event_timeout ends at its time");
	check(!wait_event_timeout(&stop_wait,true,100),"and at once on what is true already");
	t=task_create_kernel_ex("wq-test-stop",stopped_main,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!check(t&&!task_start(t),"a task waiting in wait_event"))return;
	task_msleep(50);
	check(kthread_stop(t)==7,"kthread_stop ends it and has its exit code");
}

static int workqueue_selftest(void){
	passed=failed=0;
	test_basic();
	test_cancel();
	test_delayed();
	test_ordered();
	test_flush_queue();
	test_wait_event();
	log_info("workqueue self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(workqueue,"workqueue","Work queue self test",workqueue_selftest,SELFTEST_DEFAULT);
