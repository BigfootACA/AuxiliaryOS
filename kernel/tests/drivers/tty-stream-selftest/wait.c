/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include<kernel/core/kernel.h>
#include"tty-stream-selftest-private.h"
#include<errno.h>
#include<kernel/task/exec.h>
#include<kernel/time/timer.h>

typedef struct tty_wait_fixture{
	tty_rx_subscription*subscription;
	completion entered;
	int result;
}tty_wait_fixture;

static int wait_rx(void*context){
	tty_wait_fixture*fixture=context;
	complete(&fixture->entered);
	fixture->result=tty_rx_wait(fixture->subscription,selftest_wait_budget());
	if(fixture->result==ETIMEDOUT)
		panic("selftest wait failed: TTY receiver publishes raw input; last result=%d ready=0",fixture->result);
	return 0;
}

void tty_test_wait_queue(tty_test_fixture*fixture){
	tty_wait_fixture waiting={.subscription=fixture->subscriptions[0],.result=EINPROGRESS};
	serial_configuration configuration={0};
	uint32_t control=0;
	uint64_t generation=tty_inventory_generation();
	tty_test_check(
		tty_endpoint_get_configuration(fixture->endpoints[0],&configuration)==ENOTSUP&&
		tty_endpoint_set_configuration(fixture->endpoints[0],&configuration,&configuration)==ENOTSUP&&
		tty_endpoint_get_control(fixture->endpoints[0],&control)==ENOTSUP&&tty_endpoint_set_control(fixture->endpoints[0],0)==ENOTSUP,
		"unimplemented serial configuration and control callbacks stay unsupported"
	);
	tty_test_check(tty_inventory_generation()==generation,"rejected configuration changes never publish a false hardware update");
	tty_test_check(tty_rx_wait(NULL,1)==EINVAL,"raw wait rejects a missing subscription");
	tty_test_check(tty_rx_wait(waiting.subscription,0)==ETIMEDOUT,"empty raw wait with zero timeout never queues the caller");
	uint64_t before=timer_read_milliseconds();
	int r=tty_rx_wait(waiting.subscription,10);
	uint64_t after=timer_read_milliseconds();
	tty_test_check(r==ETIMEDOUT&&after>=before+8,"empty guarded raw wait sleeps until its bounded deadline");
	completion_init(&waiting.entered,"tty-raw-wait-entered");
	task*thread=task_create_kernel_ex("tty-raw-wait-test",wait_rx,&waiting,TASK_PRIORITY_DEFAULT,false);
	if(!tty_test_check(thread!=NULL,"create a concurrent raw waiter"))return;
	task*pin=task_get(thread);
	if(task_start(thread)){
		tty_test_check(false,"start concurrent raw waiter");
		user_task_discard(thread);
		task_put(pin);
		return;
	}
	tty_test_check(selftest_wait_completion(&waiting.entered)==0,"raw waiter enters before injected receive data");
	tty_test_check(tty_test_feed(fixture,"w\n",2)==0,"feed original bytes through the actual receiver for guarded wait");
	int code=-1;
	tty_test_check(selftest_task_join(thread,&code)==0&&!code&&waiting.result==0,"guarded raw wait cannot lose the receive transition");
	task_put(pin);
	tty_test_check(tty_rx_wait(waiting.subscription,0)==0,"queued raw input is level-ready without a delay");
	tty_test_check(
		tty_test_expect_raw(fixture->subscriptions[0],"w\n",2)&&tty_test_expect_raw(fixture->subscriptions[1],"w\n",2)&&
		tty_test_expect_line(fixture->files[0],"w\n",2),
		"waiting observes readiness without consuming raw or canonical bytes"
	);
}
