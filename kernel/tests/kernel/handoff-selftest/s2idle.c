// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "s2idle-selftest"
#include"handoff-test-private.h"
#include"../../../drivers/power/suspend-private.h"
#include"../kexec-selftest/kexec-test-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-pm.h>
#include<kernel/core/driver.h>
#include<kernel/core/reboot.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/rtc.h>

#define TEST_OWNER UINT64_MAX

static unsigned passed,failed;
static handoff_user user;
static uint32_t heartbeat;
static uint64_t wait_start,wait_end;
static bool frozen,unchanged,hook_ran;
static unsigned alarm_publications;
static ipcbus_kconn*events_bus;

extern void rtc_ipcbus_test_set_publish_hook(void(*hook)(void*),void*priv);
extern void rtc_ipcbus_test_flush_alarm(void);

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",what);}
	return ok;
}

static void sample(sched_handoff*handoff,bool resumed){
	if(resumed){
		wait_end=timer_read_milliseconds();
		unchanged=handoff_user_count(&user)==heartbeat;
	}else{
		sched_handoff_info info={0};
		frozen=!sched_handoff_query(handoff,&info)&&info.state==SCHED_HANDOFF_FROZEN&&
			info.frozen==info.participants&&info.participants&&info.parked_cpus==info.secondary_cpus;
		heartbeat=handoff_user_count(&user);
		wait_start=timer_read_milliseconds();
	}
}

static bool arm(void){
	timespec now;
	if(rtc_read_time(&now))return false;
	rtc_alarm alarm={.time={.tv_sec=now.tv_sec+4},.enabled=true};
	return !rtc_set_alarm(&alarm);
}

static bool completed(uint64_t cycle,suspend_status*out){
	uint64_t deadline=timer_read_milliseconds()+8000;
	do{
		suspend_get_status(out);
		if(out->cycle>cycle&&out->phase==SUSPEND_AWAKE)return true;
		task_msleep(10);
	}while(timer_read_milliseconds()<deadline);
	return false;
}

static bool transition(const suspend_status*s,const char*result,const char*reason){
	uint64_t deadline=timer_read_milliseconds()+1000;
	while(timer_read_milliseconds()<deadline){
		struct ipcbus_recv_ent entry;
		size_t n;
		if(ipcbus_kconn_recv(events_bus,NULL,0,&entry,1,100,&n)||!n)continue;
		if(entry.off==IPCBUS_OFF_NONE)continue;
		ipcbus_view v=ipcbus_kconn_value(events_bus,&entry);
		const char*got_result=ipcbus_view_string(ipcbus_view_get(v,"result"),NULL);
		const char*got_reason=ipcbus_view_string(ipcbus_view_get(v,"reason"),NULL);
		int64_t cycle,seq,error;
		bool valid=got_result&&!strcmp(got_result,result)&&got_reason&&!strcmp(got_reason,reason)&&
			ipcbus_view_int(ipcbus_view_get(v,"cycle"),&cycle)&&cycle==(int64_t)s->cycle&&
			ipcbus_view_int(ipcbus_view_get(v,"seq"),&seq)&&seq>0&&seq<=(int64_t)s->seq&&
			ipcbus_view_int(ipcbus_view_get(v,"errno"),&error)&&error==s->error;
		(void)ipcbus_kconn_recv(events_bus,&entry.handle,1,NULL,0,0,&n);
		if(valid)return true;
	}
	return false;
}

static void invalidate_epoch(void){
	wake_source*source;
	if(!wake_source_register("epoch-test",&source)&&!wake_source_unregister(source))hook_ran=true;
}

static void alarm_published(void*arg){
	(void)arg;
	__atomic_add_fetch(&alarm_publications,1,__ATOMIC_RELEASE);
}

static void repeated_irq(void){
	wake_source*source=NULL;
	if(!check(!wake_source_register("rtc-test",&source),"register an IRQ source"))return;
	wake_source_set_irq(source,true);
	check(!wake_source_signal_irq(source),"an unarmed source does not signal a wake");
	wake_source_arm_irq(source,true);
	uint64_t first=wake_source_signal_irq(source);
	wake_source_arm_irq(source,true);
	uint64_t second=wake_source_signal_irq(source);
	check(first&&second>first,"repeated alarms get distinct wake tickets");
	wake_source_finish_irq(source,first);
	check(wake_active_count()==1,"late completion cannot relax a newer IRQ");
	wake_source_finish_irq(source,second);
	check(!wake_active_count(),"the newest completion releases the IRQ hold");
	wake_source_unregister(source);
}

static void reboot_suspend_case(void){
	unsigned before;
	int error;
	if(cmdline_lookup("reboot_no_action_test")<0)return;
	before=suspend_test_inhibitors();
	error=kern_reboot(REBOOT_SUSPEND);
	check(error==ENOTSUP,"a suspend request without an action reports ENOTSUP");
	check(suspend_test_inhibitors()==before,
		"a returned suspend request releases its reboot inhibitor");
}

static void abort_case(void){
	suspend_status before,after;
	suspend_get_status(&before);
	hook_ran=false;
	suspend_test_hooks(invalidate_epoch,NULL);
	if(check(arm(),"arm RTC before invalidating the preparation ticket")){
		check(completed(before.cycle,&after),"preparation returns to awake");
		check(hook_ran&&after.entries==before.entries&&after.aborts==before.aborts+1&&
			after.reason==SUSPEND_HELD&&after.error==EAGAIN,"a stale wake epoch aborts before idle");
		check(transition(&after,"aborted","held"),"the aborted cycle has a matching transition event");
	}
	suspend_inhibit();
	suspend_test_hooks(NULL,NULL);
	(void)rtc_alarm_enable(false);
	suspend_allow();
}

static void rtc_case(bool block){
	suspend_status before,after;
	wake_lease_id first=0,last=0;
	uint64_t events=rtc_alarm_events();
	unsigned published=__atomic_load_n(&alarm_publications,__ATOMIC_ACQUIRE);
	suspend_get_status(&before);
	wait_start=wait_end=0;
	frozen=unchanged=false;
	if(block){
		if(!check(!wake_lease_acquire(TEST_OWNER,"first",6000,&first)&&
			!wake_lease_acquire(TEST_OWNER,"last",6000,&last),"hold two leases before arming"))goto out;
	}
	if(!check(arm(),"arm a real RTC interrupt"))goto out;
	if(block){
		check(!wake_lease_release(TEST_OWNER,first),"release the first lease");
		task_msleep(80);
		suspend_get_status(&after);
		check(after.active==1&&after.cycle==before.cycle,"one remaining wakelock prevents a sleep attempt");
		check(!wake_lease_release(TEST_OWNER,last),"release the last lease");
	}
	if(!check(completed(before.cycle,&after),"autosleep returns control after a real RTC alarm"))goto out;
	check(after.cycle==before.cycle+1&&after.entries==before.entries+1&&after.resumes==before.resumes+1&&
		after.aborts==before.aborts,"one idle entry and one completed resume are counted");
	uint64_t end=timer_read_milliseconds()+3000;
	while((rtc_alarm_events()==events||wake_active_count())&&timer_read_milliseconds()<end)
		task_msleep(1);
	check(after.reason==SUSPEND_RTC&&!after.error&&after.rtc_events==before.rtc_events+1&&
		rtc_alarm_events()==events+1,"only the confirmed RTC interrupt is recorded as the wake reason");
	check(transition(&after,"resumed","rtc"),"the resumed cycle has a matching transition event");
	check(frozen&&unchanged&&wait_start&&wait_end>wait_start+50&&after.idle_ms>before.idle_ms,
		"EL0 stays frozen and every secondary CPU stays parked while waiting for IRQ");
	check(handoff_wait_counter(mm_pinned_data(user.memory)+PAGE_SIZE+sizeof(uint32_t),heartbeat),
		"the same EL0 context executes after thaw");
	rtc_ipcbus_test_flush_alarm();
	check(__atomic_load_n(&alarm_publications,__ATOMIC_ACQUIRE)==published+2&&!wake_active_count(),
		"resumed RTC work publishes the alarm and releases its wake hold");
	log_info("cycle %llu: rtc=%llu idle=%llu ms", (unsigned long long)after.cycle,
		(unsigned long long)after.rtc_events,(unsigned long long)(wait_end-wait_start));
out:
	(void)wake_lease_owner_gone(TEST_OWNER);
	(void)rtc_alarm_enable(false);
}

/* Device phase: a fixture whose callbacks need system_wq, so they only work
 * while tasks run, and which can refuse, fail, sleep, re-arm the RTC or hold
 * a callback open for a racing machine transition. */
typedef struct s2_fake{
	int suspend_error,resume_error;
	unsigned suspends,resumes,calls,sleep_ms;
	bool rtc_rearm,suspended,work_failed;
	completion*entered,*release,*resume_entered,*resume_release;
	work_struct work;
	completion work_done;
}s2_fake;

static device*s2_parent,*s2_child;
static bool device_seen_frozen;

static void s2_work(work_struct*work){
	s2_fake*f=container_of(work,s2_fake,work);
	complete(&f->work_done);
}

/* A wait on system_wq times out instead of hanging if tasks are frozen. */
static bool s2_use_wq(s2_fake*f){
	completion_reinit(&f->work_done);
	(void)queue_work(system_wq,&f->work);
	if(!wait_for_completion_timeout(&f->work_done,2000))return true;
	f->work_failed=true;
	return false;
}

static int s2_suspend(device*dev){
	s2_fake*f=dev->data;
	f->calls++;
	if(f->entered)complete(f->entered);
	if(f->release)while(wait_for_completion(f->release))task_yield();
	if(f->rtc_rearm){
		timespec now;
		rtc_alarm alarm={.enabled=true};
		/* Two seconds out: one could already be the RTC's current second. */
		if(!rtc_read_time(&now)){
			alarm.time.tv_sec=now.tv_sec+2;
			(void)rtc_set_alarm(&alarm);
		}
		task_msleep(2500);
	}
	if(f->sleep_ms)task_msleep(f->sleep_ms);
	if(f->suspend_error)return f->suspend_error;
	if(!s2_use_wq(f))return ETIMEDOUT;
	f->suspends++;
	f->suspended=true;
	return 0;
}

static int s2_resume(device*dev){
	s2_fake*f=dev->data;
	if(f->resume_entered)complete(f->resume_entered);
	if(f->resume_release)while(wait_for_completion(f->resume_release))task_yield();
	f->resumes++;
	f->suspended=false;
	if(!s2_use_wq(f))return ETIMEDOUT;
	return f->resume_error;
}

static const driver s2_driver={
	.id="s2idle-devpm-selftest",.name="s2idle device phase fixture",.type=DRIVER_GENERIC,
	.data_size=sizeof(s2_fake),.features={.manual_power=true},.suspend=s2_suspend,.resume=s2_resume,
};

static s2_fake*s2(device*dev){return dev->data;}

static device*s2_make(device*parent,const char*id){
	device*dev=device_create_by_driver(&s2_driver);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	s2_fake*f=dev->data;
	INIT_WORK(&f->work,s2_work);
	completion_init(&f->work_done,"s2idle-devpm-work");
	if(device_register(parent,dev)||driver_call_probe(dev)){
		(void)device_unregister(dev);
		if(dev->parent||dev->unregistering)return NULL;
		free(dev->data);free(dev);
		return NULL;
	}
	return dev;
}

static void s2_drop(device*dev){
	if(!dev||device_unregister(dev))return;
	free(dev->data);free(dev);
}

static void s2_reset(void){
	device*all[]={s2_parent,s2_child};
	for(size_t i=0;i<ARRAY_SIZE(all);i++){
		s2_fake*f=s2(all[i]);
		f->suspend_error=f->resume_error=0;
		f->suspends=f->resumes=f->calls=f->sleep_ms=0;
		f->rtc_rearm=f->suspended=f->work_failed=false;
		f->entered=f->release=f->resume_entered=f->resume_release=NULL;
	}
	device_seen_frozen=false;
	/* One failed case must not leave the next without autosleep. */
	suspend_status s;
	suspend_get_status(&s);
	if(!s.autosleep)(void)suspend_start(TEST_OWNER,NULL);
	suspend_test_retry_reset();
}

/* Bounded, so a broken device phase fails the case instead of the boot. */
static bool reached(completion*c){
	return !wait_for_completion_timeout(c,15000);
}

static void device_prepared(void){
	device_seen_frozen=s2(s2_child)->suspended&&s2(s2_parent)->suspended;
}

static void quiet_alarm(void){
	suspend_inhibit();
	(void)rtc_alarm_enable(false);
	suspend_allow();
}

static bool restart_autosleep(void){
	suspend_status s;
	suspend_get_status(&s);
	return s.autosleep||!suspend_start(TEST_OWNER,NULL);
}

static void device_resume_case(void){
	suspend_status before,after;
	s2_reset();
	suspend_get_status(&before);
	suspend_test_hooks(device_prepared,NULL);
	if(check(arm(),"device phase: arm a real RTC interrupt")&&
		check(completed(before.cycle,&after),"device phase: the cycle completes")){
		check(after.entered&&after.reason==SUSPEND_RTC&&!after.error,"device phase: the cycle resumes from the RTC");
		check(device_seen_frozen,"device phase: devices are suspended while tasks are frozen");
		check(s2(s2_child)->suspends==1&&s2(s2_parent)->suspends==1&&s2(s2_child)->resumes==1&&
			s2(s2_parent)->resumes==1&&!s2(s2_child)->work_failed&&!s2(s2_parent)->work_failed,
			"device phase: suspended once before the freeze and resumed once after the thaw");
		check(after.autosleep&&!after.device_resume_errors&&!after.last_device[0],"device phase: a clean cycle reports no device");
	}
	suspend_test_hooks(NULL,NULL);
	quiet_alarm();
}

static void device_refusal_case(void){
	suspend_status before,after;
	s2_reset();
	s2(s2_parent)->suspend_error=EBUSY;
	suspend_get_status(&before);
	hook_ran=false;
	suspend_test_hooks(invalidate_epoch,NULL);
	if(check(arm(),"device refusal: arm the RTC")&&check(completed(before.cycle,&after),"device refusal: the cycle returns")){
		check(!after.entered&&after.aborts==before.aborts+1&&after.reason==SUSPEND_DEVICE&&after.error==EBUSY&&
			!strcmp(after.last_device,s2_parent->id),"device refusal: aborts with reason device and names it");
		check(!hook_ran,"device refusal: the freeze never starts");
		check(s2(s2_child)->resumes==1&&!s2(s2_parent)->resumes,"device refusal: the child rolls back, the parent is not resumed");
		check(transition(&after,"aborted","device"),"device refusal: a matching transition event");
	}
	suspend_test_hooks(NULL,NULL);
	quiet_alarm();
}

static void device_wake_case(void){
	suspend_status before,after;
	s2_reset();
	s2(s2_child)->rtc_rearm=true;
	suspend_get_status(&before);
	if(check(arm(),"device wake: arm the RTC")&&check(completed(before.cycle,&after),"device wake: the cycle returns")){
		check(!after.entered&&after.reason==SUSPEND_RTC&&after.error==EAGAIN,"device wake: an RTC IRQ in the device phase aborts as rtc");
		check(!s2(s2_parent)->calls&&s2(s2_child)->resumes==1,"device wake: the next device sees the wake and the first rolls back");
	}
	quiet_alarm();
}

typedef struct inhibit_probe{
	completion entered;
	completion release;
}inhibit_probe;

static void device_inhibit_case(void){
	static inhibit_probe probe;
	suspend_status before,after;
	s2_reset();
	completion_init(&probe.entered,"s2idle-devpm-entered");
	s2(s2_child)->entered=&probe.entered;
	s2(s2_child)->sleep_ms=500;
	unsigned held=suspend_test_inhibitors();
	suspend_get_status(&before);
	if(!check(arm(),"device inhibit: arm the RTC"))return;
	if(check(reached(&probe.entered),"device inhibit: the device phase runs")){
		check(suspend_inhibit_timeout(50)==ETIMEDOUT&&suspend_test_inhibitors()==held+1,
			"device inhibit: a bounded inhibit times out and keeps its inhibitor");
		suspend_allow();
	}
	check(completed(before.cycle,&after),"device inhibit: the interrupted cycle returns");
	s2_reset();
	completion_init(&probe.entered,"s2idle-devpm-entered");
	s2(s2_child)->entered=&probe.entered;
	s2(s2_child)->sleep_ms=500;
	suspend_get_status(&before);
	if(check(arm(),"device inhibit: arm again")&&check(reached(&probe.entered),"device inhibit: in the phase again")){
		suspend_inhibit();
		suspend_get_status(&after);
		check(after.phase==SUSPEND_AWAKE&&s2(s2_child)->resumes==s2(s2_child)->suspends&&!s2(s2_child)->suspended,
			"device inhibit: an inhibit from another task waits for device resume");
		(void)rtc_alarm_enable(false);
		suspend_allow();
	}
	s2(s2_child)->entered=NULL;
	quiet_alarm();
}

static void device_resume_error_case(void){
	suspend_status before,after;
	s2_reset();
	s2(s2_parent)->suspend_error=EBUSY;
	s2(s2_child)->resume_error=EIO;
	suspend_get_status(&before);
	if(check(arm(),"rollback error: arm the RTC")&&check(completed(before.cycle,&after),"rollback error: the cycle returns")){
		check(!after.autosleep&&after.reason==SUSPEND_DEVICE&&after.device_resume_errors==1&&
			!strcmp(after.last_device,s2_parent->id),"rollback error: a failed rollback resume stops autosleep");
	}
	quiet_alarm();
	check(restart_autosleep(),"rollback error: restart autosleep");
	s2_reset();
	s2(s2_child)->resume_error=EIO;
	suspend_get_status(&before);
	if(check(arm(),"resume error: arm the RTC")&&check(completed(before.cycle,&after),"resume error: the cycle returns")){
		check(after.entered&&!after.autosleep&&after.device_resume_errors==1&&!strcmp(after.last_device,s2_child->id),
			"resume error: a failed resume after idle stops autosleep");
	}
	quiet_alarm();
	check(restart_autosleep(),"resume error: restart autosleep");
}

/* A mock kexec backend: boot-exit and kexec capture devices in prepare. */
typedef struct transition_probe{
	kexec_test_fixture fixture;
	unsigned prepared;
	bool awake,resumed;
	int result;
	task*thread;
}transition_probe;

static int probe_prepare(kexec_plan*plan,void*context){
	(void)plan;
	transition_probe*t=context;
	suspend_status s;
	suspend_get_status(&s);
	t->prepared++;
	t->awake=s.phase==SUSPEND_AWAKE;
	t->resumed=!s2(s2_child)->suspended&&!s2(s2_parent)->suspended;
	return 0;
}
static int probe_quiesce(kexec_plan*plan,void*context){(void)plan;(void)context;return EIO;}
static void probe_rollback(kexec_plan*plan,void*context){(void)plan;(void)context;}
static void probe_release(kexec_plan*plan,void*context){(void)plan;(void)context;}
static void probe_commit(kexec_plan*plan,void*context){(void)plan;(void)context;panic("s2idle kexec probe committed");}
static kexec_backend_ops probe_ops;

static int transition_task(void*arg){
	transition_probe*t=arg;
	t->result=kexec_plan_prepare(t->fixture.plan,&probe_ops,t);
	if(!t->result)(void)kexec_plan_cancel(t->fixture.plan);
	return 0;
}

static bool transition_start(transition_probe*t){
	*t=(transition_probe){0};
	if(!kexec_fixture_create(&t->fixture))return false;
	t->thread=task_create_kernel_ex("s2idle-kexec",transition_task,t,TASK_PRIORITY_DEFAULT,false);
	if(t->thread&&task_start(t->thread)){task_free(t->thread);t->thread=NULL;}
	return t->thread!=NULL;
}

static void transition_finish(transition_probe*t){
	if(t->thread)(void)selftest_task_join(t->thread,NULL);
	kexec_fixture_destroy(&t->fixture);
}

static void device_transition_case(void){
	static transition_probe probe;
	static completion entered,release;
	suspend_status before,after;
	probe_ops=kexec_test_ops;
	probe_ops.name="s2idle-kexec-probe";
	probe_ops.prepare=probe_prepare;
	probe_ops.quiesce=probe_quiesce;
	probe_ops.rollback=probe_rollback;
	probe_ops.release=probe_release;
	probe_ops.commit=probe_commit;
	for(int window=0;window<2;window++){
		const char*name=window?"thaw to resume pass":"suspend pass to freeze";
		s2_reset();
		completion_init(&entered,"s2idle-devpm-window");
		completion_init(&release,"s2idle-devpm-window-release");
		if(window){
			s2(s2_parent)->resume_entered=&entered;
			s2(s2_parent)->resume_release=&release;
		}else{
			s2(s2_parent)->entered=&entered;
			s2(s2_parent)->release=&release;
		}
		suspend_get_status(&before);
		if(!check(arm(),"kexec window: arm the RTC"))break;
		if(check(reached(&entered),"kexec window: a device callback is open")){
			check(transition_start(&probe),"kexec window: start a machine transition");
			task_msleep(100);
			check(!probe.prepared,"kexec window: the transition waits while devices are suspended");
			complete(&release);
		}else complete(&release);
		check(completed(before.cycle,&after),"kexec window: the cycle returns");
		transition_finish(&probe);
		check(!probe.result&&probe.prepared==1&&probe.awake&&probe.resumed,name);
		s2(s2_parent)->entered=s2(s2_parent)->resume_entered=NULL;
		s2(s2_parent)->release=s2(s2_parent)->resume_release=NULL;
		quiet_alarm();
	}
	/* A transition that cannot wait fails cleanly, and so does a suspend request. */
	s2_reset();
	completion_init(&entered,"s2idle-devpm-window");
	s2(s2_parent)->entered=&entered;
	s2(s2_parent)->sleep_ms=1500;
	unsigned held=suspend_test_inhibitors();
	suspend_get_status(&before);
	if(check(arm(),"kexec bound: arm the RTC")&&check(reached(&entered),"kexec bound: in the phase")){
		suspend_test_transition_ms(100);
		probe=(transition_probe){0};
		if(check(kexec_fixture_create(&probe.fixture),"kexec bound: create a plan")){
			check(kexec_plan_prepare(probe.fixture.plan,&probe_ops,&probe)==EBUSY&&!probe.prepared&&
				suspend_test_inhibitors()==held,"kexec bound: a transition fails with EBUSY and never captures");
			kexec_fixture_destroy(&probe.fixture);
		}
		if(cmdline_lookup("reboot_no_action_test")>=0)
			check(kern_reboot(REBOOT_SUSPEND)==EBUSY&&suspend_test_inhibitors()==held,
				"kexec bound: a suspend request fails with EBUSY instead of overlapping");
		suspend_test_transition_ms(0);
	}
	check(completed(before.cycle,&after),"kexec bound: the cycle returns");
	s2(s2_parent)->entered=NULL;
	quiet_alarm();
}

static void device_cases(void){
	s2_parent=s2_make(drv_system,"s2idle-devpm-parent");
	s2_child=s2_parent?s2_make(s2_parent,"s2idle-devpm-child"):NULL;
	if(!check(s2_parent&&s2_child,"device phase: register a suspended parent and child"))goto out;
	device_resume_case();
	device_refusal_case();
	device_wake_case();
	device_inhibit_case();
	device_resume_error_case();
	device_transition_case();
out:
	s2_drop(s2_child);
	s2_drop(s2_parent);
	s2_child=s2_parent=NULL;
}

static int s2idle_test(void){
	suspend_status before,after;
	ipcbus_ksub*subscription=NULL;
	suspend_get_status(&before);
	passed=failed=0;
	reboot_suspend_case();
	if(!check(before.supported&&!before.autosleep&&!before.cycle,"backend is available and defaults to off"))goto done;
	if(!check(!ipcbus_kconn_create(IPCBUS_POOL_MIN,&events_bus)&&
		!ipcbus_kconn_subscribe(events_bus,"/kernel/power/suspend","Transitions",1,&subscription),
		"subscribe to completed sleep cycles"))goto done;
	repeated_irq();
	if(!check(handoff_user_start(&user),"start a real EL0 heartbeat"))goto done;
	if(!check(!suspend_start(TEST_OWNER,NULL),"enable autosleep"))goto done;
	check(suspend_start(TEST_OWNER-1,NULL)==EBUSY,"only one connection controls autosleep");
	task_msleep(50);
	suspend_get_status(&after);
	check(after.cycle==before.cycle,"no armed wake source means no attempt");
	abort_case();
	suspend_inhibit();
	suspend_get_status(&before);
	if(check(arm(),"arm an alarm while a machine transition is reserved")){
		task_msleep(50);
		suspend_get_status(&after);
		check(after.cycle==before.cycle,"a machine transition excludes autosleep");
	}
	(void)rtc_alarm_enable(false);
	suspend_allow();
	rtc_ipcbus_test_set_publish_hook(alarm_published,NULL);
	suspend_test_hooks(NULL,sample);
	for(unsigned i=0;i<3;i++)rtc_case(i==0);
	device_cases();
done:
	suspend_stop(TEST_OWNER);
	suspend_inhibit();
	suspend_test_hooks(NULL,NULL);
	rtc_ipcbus_test_flush_alarm();
	rtc_ipcbus_test_set_publish_hook(NULL,NULL);
	suspend_allow();
	handoff_user_stop(&user);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(events_bus)ipcbus_kconn_destroy(events_bus);
	events_bus=NULL;
	log_info("s2idle self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(s2idle,"s2idle","reversible autosleep and RTC wake",s2idle_test,SELFTEST_EXPLICIT);
