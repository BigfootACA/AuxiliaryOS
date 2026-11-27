/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-hcd-notify-smp-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/log.h>
#include<kernel/mm/numa.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/usb/core/usb-internal.h"
#include"usb-selftest/usb-selftest-private.h"

typedef struct usb_hcd_notify_smp_state{
	usb_test_state state;
	usb_device device;
	completion release_done;
	completion unregister_done;
	completion workers_ready;
	completion workers_go;
	task*release_task;
	task*unregister_task;
	int unregister_result;
	unsigned passed;
	unsigned failed;
}usb_hcd_notify_smp_state;

static void usb_hcd_notify_smp_check(
	usb_hcd_notify_smp_state*test,bool condition,const char*message
){
	if(condition)test->passed++;
	else{
		test->failed++;
		log_error("FAIL: %s",message);
	}
}

static int usb_hcd_notify_smp_release(void*arg){
	usb_hcd_notify_smp_state*test=arg;
	complete(&test->workers_ready);
	(void)wait_for_completion(&test->workers_go);
	usb_hcd_release_device(&test->state.hcd,&test->device);
	complete(&test->release_done);
	return 0;
}

static int usb_hcd_notify_smp_unregister(void*arg){
	usb_hcd_notify_smp_state*test=arg;
	test->unregister_result=usb_unregister_hcd(&test->state.hcd);
	complete(&test->unregister_done);
	return 0;
}

static int usb_hcd_notify_smp_notify(void*arg){
	usb_hcd_notify_smp_state*test=arg;
	complete(&test->workers_ready);
	(void)wait_for_completion(&test->workers_go);
	for(unsigned i=0;i<256;i++)usb_hcd_notify_event(&test->state.hcd,false);
	return 0;
}

static int usb_hcd_notify_smp_selftest(void){
	usb_hcd_notify_smp_state test={0};
	cpumask_t online;
	int first,second;
	uint64_t generation;
	bool stopping=false;
	strlcpy(test.state.hcd.bus.name,"usb-notify-smp-race",sizeof(test.state.hcd.bus.name));
	test.state.hcd.bus.busnum=-1;
	test.state.hcd.ops=&test_hcd_ops;
	test.state.hcd.data=&test.state;
	test.device.bus=&test.state.hcd.bus;
	test.device.users=1;
	test.device.submitters=1;
	test.release_done=completion_initiator("usb-notify-smp-release");
	test.unregister_done=completion_initiator("usb-notify-smp-unregister");
	test.workers_ready=completion_initiator("usb-notify-smp-ready");
	test.workers_go=completion_initiator("usb-notify-smp-go");
	numa_cpu_mask(&online);
	first=cpumask_first(&online);
	second=first<0?-1:cpumask_next(&online,(unsigned)first);
	if(first<0||second<0){
		log_info("USB HCD notifier SMP self-test skipped: fewer than two CPUs");
		return 0;
	}
	usb_hcd_notify_smp_check(
		&test,usb_register_hcd(&test.state.hcd)==0,
		"register the HCD notifier race fixture"
	);
	if(!test.state.hcd.bus.registered)goto out;
	test.state.hcd.submitters=1;
	test.unregister_task=task_create_kernel_ex(
		"usb-hcd-notify-unregister",usb_hcd_notify_smp_unregister,&test,
		TASK_PRIORITY_DEFAULT,false
	);
	usb_hcd_notify_smp_check(
		&test,test.unregister_task&&
		!task_bind_cpu(test.unregister_task,first)&&
		!task_start(test.unregister_task),
		"start HCD teardown on the first CPU"
	);
	if(!test.unregister_task)goto out;
	for(unsigned i=0;i<1000&&!test.state.hcd.stopping;i++)task_msleep(1);
	stopping=test.state.hcd.stopping;
	usb_hcd_notify_smp_check(&test,stopping,"observe teardown admission closing");
	if(!stopping)goto out;
	generation=__atomic_load_n(&test.state.hcd.event_wait.generation,__ATOMIC_ACQUIRE);
	test.release_task=task_create_kernel_ex(
		"usb-hcd-notify-release",usb_hcd_notify_smp_release,&test,
		TASK_PRIORITY_DEFAULT,false
	);
	task*notify_task=task_create_kernel_ex(
		"usb-hcd-notify-event",usb_hcd_notify_smp_notify,&test,
		TASK_PRIORITY_DEFAULT,false
	);
	usb_hcd_notify_smp_check(
		&test,test.release_task&&!task_bind_cpu(test.release_task,first)&&
		!task_start(test.release_task),"start final release on the first CPU"
	);
	usb_hcd_notify_smp_check(
		&test,notify_task&&!task_bind_cpu(notify_task,second)&&
		!task_start(notify_task),"start notifications on the second CPU"
	);
	if(test.release_task&&notify_task){
		usb_hcd_notify_smp_check(
			&test,!wait_for_completion_timeout(&test.workers_ready,1000)&&
			!wait_for_completion_timeout(&test.workers_ready,1000),
			"arm both CPU workers before the concurrent trigger"
		);
		complete_all(&test.workers_go);
	}else complete_all(&test.workers_go);
	if(test.release_task)usb_hcd_notify_smp_check(
		&test,!wait_for_completion_timeout(&test.release_done,1000),
		"complete the final release without deadlock"
	);
	if(notify_task)usb_hcd_notify_smp_check(
		&test,!task_join(notify_task,NULL),"join the second CPU notifier"
	);
	if(test.unregister_task)usb_hcd_notify_smp_check(
		&test,!wait_for_completion_timeout(&test.unregister_done,1000),
		"complete HCD unregister after the concurrent release"
	);
	usb_hcd_notify_smp_check(
		&test,test.unregister_result==0,"finish HCD teardown successfully"
	);
	usb_hcd_notify_smp_check(
		&test,__atomic_load_n(&test.state.hcd.event_wait.generation,__ATOMIC_ACQUIRE)==generation+2U,
		"only the admitted final release wakes the HCD event waiters"
	);
out:
	if(test.release_task&&!test.state.hcd.submitters)
		(void)task_join(test.release_task,NULL);
	if(test.unregister_task&&test.state.hcd.bus.registered){
		(void)task_join(test.unregister_task,NULL);
		if(test.state.hcd.bus.registered)(void)usb_unregister_hcd(&test.state.hcd);
	}
	if(test.state.hcd.bus.registered)(void)usb_unregister_hcd(&test.state.hcd);
	log_info(
		"USB HCD notifier SMP self-test: %u passed, %u failed",
		test.passed,test.failed
	);
	return test.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	usb_hcd_notify_smp,"usb-hcd-notify-smp",
	"USB HCD notifier and teardown two-CPU race",usb_hcd_notify_smp_selftest,
	SELFTEST_DEFAULT
);
