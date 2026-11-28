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
#include"../../drivers/usb/core/core/core-registration.h"
#include"../../drivers/usb/core/usb-internal.h"
#include"usb-selftest/usb-selftest-private.h"

typedef struct usb_hcd_notify_smp_state{
	usb_test_state state;
	usb_device device;
	completion lock_held;
	completion probe_done;
	completion release_started;
	completion release_done;
	task*lock_task;
	task*release_task;
	int notifier_trylock;
	bool probe_go;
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
	complete(&test->release_started);
	usb_hcd_release_device(&test->state.hcd,&test->device);
	complete(&test->release_done);
	return 0;
}

static int usb_hcd_notify_smp_lock(void*arg){
	usb_hcd_notify_smp_state*test=arg;
	spinlock_lock(&usb_lock);
	complete(&test->lock_held);
	while(!__atomic_load_n(&test->probe_go,__ATOMIC_ACQUIRE))cpu_relax();
	test->notifier_trylock=spinlock_trylock(&test->state.hcd.notifier_lock);
	if(!test->notifier_trylock)
		spinlock_unlock(&test->state.hcd.notifier_lock);
	complete(&test->probe_done);
	spinlock_unlock(&usb_lock);
	return 0;
}

static int usb_hcd_notify_smp_selftest(void){
	usb_hcd_notify_smp_state test={0};
	cpumask_t online;
	int first,second,observer,binding=-1;
	bool rebound=false;
	bool probe_completed=false;
	bool release_holds_notifier=false;
	bool stopping=false;
	strlcpy(test.state.hcd.bus.name,"usb-notify-smp-race",sizeof(test.state.hcd.bus.name));
	test.state.hcd.bus.busnum=-1;
	test.state.hcd.ops=&test_hcd_ops;
	test.state.hcd.data=&test.state;
	test.device.bus=&test.state.hcd.bus;
	test.device.users=1;
	test.device.submitters=1;
	test.lock_held=completion_initiator("usb-notify-smp-lock-held");
	test.probe_done=completion_initiator("usb-notify-smp-probe-done");
	test.release_started=completion_initiator("usb-notify-smp-release-started");
	test.release_done=completion_initiator("usb-notify-smp-release");
	numa_cpu_mask(&online);
	first=cpumask_first(&online);
	second=first<0?-1:cpumask_next(&online,(unsigned)first);
	observer=second<0?-1:cpumask_next(&online,(unsigned)second);
	if(first<0||second<0||observer<0){
		log_info("USB HCD notifier SMP self-test skipped: fewer than three CPUs");
		return 0;
	}
	if(task_get_cpu_binding(task_current(),&binding)||task_bind_cpu(task_current(),observer)){
		log_info("USB HCD notifier SMP self-test skipped: observer CPU binding failed");
		return 0;
	}
	rebound=true;
	task_yield();
	usb_hcd_notify_smp_check(
		&test,usb_register_hcd(&test.state.hcd)==0,
		"register the HCD notifier race fixture"
	);
	if(!test.state.hcd.bus.registered)goto out;
	test.state.hcd.submitters=1;
	__atomic_store_n(&test.state.hcd.stopping,true,__ATOMIC_RELEASE);
	test.state.hcd.event_admission=false;
	stopping=true;
	usb_hcd_notify_smp_check(&test,stopping,"observe teardown admission closing");
	test.lock_task=task_create_kernel_ex(
		"usb-hcd-notify-lock",usb_hcd_notify_smp_lock,&test,
		TASK_PRIORITY_DEFAULT,false
	);
	usb_hcd_notify_smp_check(
		&test,test.lock_task&&!task_bind_cpu(test.lock_task,second)&&
		!task_start(test.lock_task),"start the USB topology lock holder"
	);
	if(test.lock_task)usb_hcd_notify_smp_check(
		&test,!wait_for_completion_timeout(&test.lock_held,1000),
		"hold usb_lock on the second CPU before the final release"
	);
	test.release_task=task_create_kernel_ex(
		"usb-hcd-notify-release",usb_hcd_notify_smp_release,&test,
		TASK_PRIORITY_DEFAULT,false
	);
	usb_hcd_notify_smp_check(
		&test,test.release_task&&!task_bind_cpu(test.release_task,first)&&
		!task_start(test.release_task),"start final release on the first CPU"
	);
	if(test.release_task){
		usb_hcd_notify_smp_check(
			&test,!wait_for_completion_timeout(&test.release_started,1000),
			"start the final release while usb_lock is held"
		);
		for(unsigned i=0;i<100&&!spinlock_locked(&test.state.hcd.notifier_lock);i++)
			task_msleep(1);
		release_holds_notifier=spinlock_locked(&test.state.hcd.notifier_lock)!=0;
		__atomic_store_n(&test.probe_go,true,__ATOMIC_RELEASE);
		probe_completed=!wait_for_completion_timeout(&test.probe_done,1000);
		usb_hcd_notify_smp_check(
			&test,probe_completed,
			"complete the notifier lock probe"
		);
		usb_hcd_notify_smp_check(
			&test,(test.notifier_trylock!=0)==release_holds_notifier,
			"notifier probe agrees with the release lock state"
		);
		usb_hcd_notify_smp_check(
			&test,!release_holds_notifier,
			"the final release does not hold notifier_lock while waiting for usb_lock"
		);
	}
	if(test.release_task)usb_hcd_notify_smp_check(
		&test,!wait_for_completion_timeout(&test.release_done,1000),
		"complete the final release without deadlock"
	);
	if(test.lock_task)usb_hcd_notify_smp_check(
		&test,!task_join(test.lock_task,NULL),"join the second CPU lock holder"
	);
out:
	__atomic_store_n(&test.probe_go,true,__ATOMIC_RELEASE);
	if(test.lock_task)(void)task_join(test.lock_task,NULL);
	if(test.release_task&&!test.state.hcd.submitters)
		(void)task_join(test.release_task,NULL);
	if(test.state.hcd.bus.registered){
		spinlock_lock(&usb_lock);
		usb_hcd**at;
		for(at=&hcds;*at&&*at!=&test.state.hcd;at=&(*at)->next);
		if(*at)*at=test.state.hcd.next;
		test.state.hcd.next=NULL,test.state.hcd.bus.registered=false,test.state.hcd.bus.hcd=NULL;
		spinlock_unlock(&usb_lock);
	}
	if(rebound){
		(void)task_bind_cpu(task_current(),binding);
		task_yield();
	}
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
