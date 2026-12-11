// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "s2idle-selftest"
#include"handoff-test-private.h"
#include"../../../drivers/power/suspend-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/reboot.h>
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
