/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-rtc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/power/suspend.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/time/rtc.h>
#include<kernel/time/timer.h>

extern void rtc_ipcbus_test_set_publish_hook(void(*hook)(void*),void*priv);
extern void rtc_ipcbus_test_flush_alarm(void);
extern int syscall_time_set(const timespec*value);
extern void rtc_alarm_test_set_notify_hook(void(*hook)(void*),void*priv);
extern bool rtc_test_last_alarm_event(uint64_t*generation,
	bool*have_deadline,timespec*deadline);
extern bool pl031_test_alarm_irq(device*dev);
extern void rtc_test_reset_alarm_calls(void);
extern void rtc_test_alarm_calls(unsigned*enable,unsigned*set);

static unsigned passed,failed;
static uint8_t property_value[8192];
static uint8_t reply[2048];
static uint8_t request_data[256];
static int64_t rtc_instance;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int finish(ipcbus_writer*w,const void**data,size_t*length){
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length<=sizeof(request_data)){
		memcpy(request_data,*data,*length);
		*data=request_data;
	}
	ipcbus_writer_fini(w);
	return r;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*data,size_t length,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,data,length,reply,sizeof(reply),
		out_len,&status,0);
	return r?:status<0?-status:0;
}

static int set_time(ipcbus_kconn*conn,const char*path,int64_t sec){
	ipcbus_writer w;
	const void*data;
	size_t length=0,out=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,rtc_instance);
	ipcbus_write_key(&w,"unix_sec");ipcbus_write_int(&w,sec);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return call(conn,path,"SetTime",data,length,&out);
}

static int set_alarm(ipcbus_kconn*conn,const char*path,int64_t enabled,
	int64_t sec,bool with_time){
	ipcbus_writer w;
	const void*data;
	size_t length=0,out=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,rtc_instance);
	ipcbus_write_key(&w,"enabled");ipcbus_write_int(&w,enabled);
	if(with_time){ipcbus_write_key(&w,"unix_sec");ipcbus_write_int(&w,sec);}
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return call(conn,path,"SetAlarm",data,length,&out);
}

static int empty_call(ipcbus_kconn*conn,const char*path,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t length=0,out=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return call(conn,path,name,data,length,&out);
}

static int recv_alarm(ipcbus_kconn*conn,int64_t*sec,int64_t*generation,
	bool*have_time){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<6;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		ipcbus_view value=ipcbus_view_get(view,"unix_sec");
		int64_t number;
		*have_time=value.at&&ipcbus_view_int(value,&number);
		if(*have_time)*sec=number;
		r=ipcbus_view_int(ipcbus_view_get(view,"sequence"),&number)&&
			number>0&&ipcbus_view_int(ipcbus_view_get(view,"generation"),
			generation)?0:EBADMSG;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static void drain_alarm_events(ipcbus_kconn*conn){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	for(unsigned attempt=0;attempt<8;attempt++){
		if(ipcbus_kconn_recv(conn,NULL,0,&ent,1,0,&got)<0||!got)return;
		if(ent.type!=IPCBUS_MSG_EVENT&&ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
}

static int recv_changed(ipcbus_kconn*conn,int64_t*sequence){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<8;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		const char*field=ipcbus_view_string(ipcbus_view_get(view,"field"),NULL);
		int64_t number;
		r=!field||strcmp(field,"time")||
			!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&number)||
			number<1?EBADMSG:0;
		if(!r)*sequence=number;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		if(!r)return 0;
	}
	return EAGAIN;
}

static void test_alarm_read_error(const char*path){
	ipcbus_view value;
	check(!rtc_test_inject_read_alarm_error(EIO),
		"inject an RTC alarm read failure");
	check(get(path,"Alarm",&value)==EIO,
		"Alarm read propagates the RTC driver error");
}

typedef struct rtc_lock_probe{
	bool called,masked;
}rtc_lock_probe;

static void rtc_lock_probe_hook(void*priv){
	rtc_lock_probe*probe=priv;
	probe->called=true;
	probe->masked=!irq_enabled();
}

static void test_alarm_lock_notify(device*dev,ipcbus_kconn*conn){
	rtc_lock_probe probe={0};
	rtc_alarm_event event={0};
	event.generation=0x5254434c4f434b01ULL;
	event.valid=true;
	event.alarm.enabled=true;
	event.alarm.time.tv_sec=1700000000;
	rtc_alarm_test_set_locked_hook(rtc_lock_probe_hook,&probe);
	rtc_alarm_notify(dev,&event);
	rtc_alarm_test_set_locked_hook(NULL,NULL);
	rtc_ipcbus_test_flush_alarm();
	drain_alarm_events(conn);
	check(probe.called&&probe.masked&&irq_enabled(),
		"RTC alarm capture masks interrupts while holding rtc_lock");
}

static void test_set_time_notification(ipcbus_kconn*conn,const char*path,
	int64_t epoch){
	ipcbus_kconn*time_conn=NULL;
	ipcbus_ksub*time_subscription=NULL;
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int64_t sequence=0;
	if(!check(!ipcbus_kconn_create(0,&time_conn)&&time_conn&&
	   !ipcbus_kconn_subscribe(time_conn,path,"Changed",0,
	   &time_subscription),
	   "subscribe a dedicated RTC time-change connection"))goto out;
	check(!set_time(conn,path,epoch),
		"SetTime updates the RTC for notification accounting");
	check(!recv_changed(time_conn,&sequence)&&sequence>0,
		"SetTime publishes one RTC time change");
	check(!ipcbus_kconn_recv(time_conn,NULL,0,&ent,1,50,&got)&&!got,
		"SetTime publishes no duplicate RTC time change");
out:
	if(time_subscription)ipcbus_ksub_destroy(time_subscription);
	if(time_conn)ipcbus_kconn_destroy(time_conn);
	drain_alarm_events(conn);
}

typedef struct rtc_publish_race{
	completion entered,release;
}rtc_publish_race;

typedef struct rtc_alarm_race{
	device*dev;
	completion entered,release,done;
	bool fired;
}rtc_alarm_race;

static void rtc_publish_pause_hook(void*priv){
	rtc_publish_race*race=priv;
	complete(&race->entered);
	wait_for_completion(&race->release);
}

static void rtc_alarm_publish_hook(void*priv){
	rtc_publish_race*race=priv;
	complete(&race->entered);
	wait_for_completion(&race->release);
}

static void rtc_alarm_race_hook(void*priv){
	rtc_alarm_race*race=priv;
	complete(&race->entered);
	wait_for_completion(&race->release);
}

static int rtc_alarm_race_worker(void*priv){
	rtc_alarm_race*race=priv;
	race->fired=pl031_test_alarm_irq(race->dev);
	complete(&race->done);
	return 0;
}

static task*rtc_alarm_race_start(device*dev,rtc_alarm_race*race){
	memzero(race,sizeof(*race));
	race->dev=dev;
	completion_init(&race->entered,"rtc-alarm-race-entered");
	completion_init(&race->release,"rtc-alarm-race-release");
	completion_init(&race->done,"rtc-alarm-race-done");
	rtc_alarm_test_set_notify_hook(rtc_alarm_race_hook,race);
	task*worker=task_create_kernel_ex("rtc-alarm-race",
		rtc_alarm_race_worker,race,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		rtc_alarm_test_set_notify_hook(NULL,NULL);
		return NULL;
	}
	return worker;
}

static void rtc_alarm_race_finish(rtc_alarm_race*race,task*worker){
	complete_all(&race->release);
	if(worker)task_join(worker,NULL);
	rtc_alarm_test_set_notify_hook(NULL,NULL);
}

static int rtc_alarm_race_run(device*dev,rtc_alarm*next,uint64_t generation,
	rtc_alarm_race*race){
	task*worker=rtc_alarm_race_start(dev,race);
	int r;
	if(!worker)return ENOMEM;
	if((r=selftest_wait_completion(&race->entered)))goto fail;
	if((r=rtc_set_alarm_tagged(next,generation,NULL)))goto fail;
	complete_all(&race->release);
	task_join(worker,NULL);
	rtc_alarm_test_set_notify_hook(NULL,NULL);
	return race->fired?0:EIO;
fail:
	rtc_alarm_race_finish(race,worker);
	return r;
}

static void test_ipcbus_alarm_generation(ipcbus_kconn*conn,device*dev){
	const uint64_t generation_a=0x4950434100000001ULL;
	const uint64_t generation_b=0x4950434200000002ULL;
	rtc_alarm first={.enabled=true},second={.enabled=true},off={.enabled=false};
	rtc_alarm_race race={0};
	timespec now={0};
	int64_t sec=0,generation=0;
	bool have_time=false;
	int r;
	if(!check(!rtc_read_time(&now),"read the RTC before the ipcbus alarm race"))
		goto out;
	first.time.tv_sec=now.tv_sec+60;
	second.time.tv_sec=now.tv_sec+120;
	if(!check(!rtc_set_alarm_tagged(&first,generation_a,NULL),
		"arm the ipcbus alarm race"))goto out;
	r=rtc_alarm_race_run(dev,&second,generation_b,&race);
	if(r)log_error("ipcbus alarm race setup failed: %s",strerror(r));
	check(!r,
		"pause the PL031 IRQ before its ipcbus publication");
	check(!recv_alarm(conn,&sec,&generation,&have_time)&&have_time&&
		generation==(int64_t)generation_a&&sec==first.time.tv_sec,
		"ipcbus publishes the captured generation instead of rearmed B");
out:
	(void)rtc_set_alarm_tagged(&off,0,NULL);
}

static void test_pl031_alarm_generation(device*dev){
	const uint64_t generation_a=0x504c303100000001ULL;
	const uint64_t generation_b=0x504c303100000002ULL;
	rtc_alarm first={.enabled=true},second={.enabled=true},off={.enabled=false};
	rtc_alarm_race race={0};
	timespec now={0},deadline={0};
	uint64_t generation=0;
	bool have_deadline=false;
	int r;
	if(!check(!rtc_read_time(&now),"read the RTC before the PL031 alarm race"))
		goto out;
	first.time.tv_sec=now.tv_sec+60;
	second.time.tv_sec=now.tv_sec+120;
	if(!check(!rtc_set_alarm_tagged(&first,generation_a,NULL),
		"arm the PL031 alarm race"))goto out;
	r=rtc_alarm_race_run(dev,&second,generation_b,&race);
	if(r)log_error("PL031 alarm race setup failed: %s",strerror(r));
	check(!r,
		"pause the PL031 IRQ before its core publication");
	check(rtc_test_last_alarm_event(&generation,&have_deadline,&deadline)&&
		generation==generation_a&&have_deadline&&
		deadline.tv_sec==first.time.tv_sec,
		"PL031 keeps the fired generation across a concurrent rearm");
out:
	(void)rtc_set_alarm_tagged(&off,0,NULL);
}

static void test_wake_notification(device*dev,ipcbus_kconn*conn){
	wake_source*source=NULL;
	rtc_alarm_event event={0};
	uint64_t baseline=0,ticket=0;
	int64_t sec=0,generation=0;
	bool have_time=false;
	bool registered=false;
	rtc_ipcbus_test_flush_alarm();
	drain_alarm_events(conn);
	if(!check(!wake_source_register("rtc-ipcbus-wake",&source)&&source,
	   "register an RTC wake source"))return;
	registered=true;
	baseline=wake_active_count();
	event.generation=0x52544357414b4500ULL;
	event.valid=false;
	wake_source_set_irq(source,false);
	wake_source_arm_irq(source,true);
	ticket=wake_source_signal_irq(source);
	if(check(!ticket&&wake_active_count()==baseline,
	   "an unarmed RTC wake source returns no ticket")){
		rtc_alarm_notify_wakeup(dev,&event,source,ticket);
		rtc_ipcbus_test_flush_alarm();
		check(!recv_alarm(conn,&sec,&generation,&have_time)&&!have_time&&
			generation==(int64_t)event.generation,
			"an RTC alarm without a wake ticket still publishes its event");
	}
	if(!suspend_wake_irq_enabled()){
		log_info("RTC wake IRQ tickets skipped: boot with s2idle_backend and no reboot deadline");
		goto out;
	}
	wake_source_set_irq(source,true);
	wake_source_arm_irq(source,true);
	ticket=wake_source_signal_irq(source);
	if(check(ticket&&wake_active_count()==baseline+1,
	   "signal an RTC wake IRQ ticket")){
		rtc_alarm_notify_wakeup(dev,NULL,source,ticket);
		check(wake_active_count()==baseline,
			"a NULL alarm event finishes the RTC wake IRQ ticket");
		if(wake_active_count()!=baseline)
			wake_source_finish_irq(source,ticket);
	}
	wake_source_arm_irq(source,true);
	ticket=wake_source_signal_irq(source);
	event.generation=0x52544357414b4501ULL;
	event.valid=true;
	event.alarm.enabled=true;
	event.alarm.time.tv_sec=1700000100;
	if(check(ticket&&wake_active_count()==baseline+1,
	   "signal a second RTC wake IRQ ticket")){
		rtc_alarm_notify_wakeup(dev,&event,source,ticket);
		rtc_ipcbus_test_flush_alarm();
		check(wake_active_count()==baseline,
			"a non-NULL alarm event finishes the RTC wake IRQ ticket");
		if(wake_active_count()!=baseline)
			wake_source_finish_irq(source,ticket);
		drain_alarm_events(conn);
		log_info("RTC wake IRQ tickets checked");
	}
out:
	if(registered){
		wake_source_set_irq(source,false);
		(void)wake_source_unregister(source);
	}
}

typedef struct rtc_worker{
	device*dev;
	completion done;
}rtc_worker;

static int rtc_notify_worker(void*priv){
	rtc_worker*worker=priv;
	rtc_ipcbus_alarm_notify(worker->dev,0,NULL);
	complete(&worker->done);
	return 0;
}

static int rtc_remove_worker(void*priv){
	rtc_worker*worker=priv;
	rtc_ipcbus_unregister(worker->dev);
	complete(&worker->done);
	return 0;
}

static int rtc_selftest(void){
	device*dev=rtc_device_get();
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	char path[160];
	int64_t number,epoch,nsec;
	bool flag;
	passed=failed=0;
	if(!check(dev,"an RTC device is registered"))goto out;
	if(kobject_bus_path(path,sizeof(path),"/kernel/rtc",dev->id)){
		check(false,"format the RTC object path");
		goto out;
	}
	ipcbus_view instance_view;
	if(!check(!get(path,"Info",&value),"read RTC Info"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_MAP&&
		ipcbus_view_get(value,"name").at,"Info reports a name");
	check(ipcbus_view_bool(ipcbus_view_get(value,"has_alarm"),
		&flag)&&flag,"Info reports alarm support");
	check(ipcbus_view_int(ipcbus_view_get(value,"range_min_sec"),&number)&&number==0&&
		ipcbus_view_int(ipcbus_view_get(value,"range_max_sec"),&number)&&
		number==(int64_t)UINT32_MAX&&
		ipcbus_view_int(ipcbus_view_get(value,"horizon_sec"),&number)&&number==0,
		"Info reports the alarm range and horizon");
	if(!check(!get(path,"Instance",&instance_view)&&
	   ipcbus_view_int(instance_view,&rtc_instance)&&rtc_instance>0,
	   "Instance identifies this RTC provider lifetime"))goto out;
	if(!check(!get(path,"Time",&value),"read RTC Time"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),&epoch)&&
		ipcbus_view_int(ipcbus_view_get(value,"nsec"),&nsec)&&
		nsec>=0&&nsec<1000000000L&&
		ipcbus_view_bool(ipcbus_view_get(value,"valid"),&flag)&&flag,
		"Time reports a valid wall clock");
	if(!check(!get(path,"Capabilities",&value),"read RTC Capabilities"))
		goto out;
	check(ipcbus_view_bool(ipcbus_view_get(value,"set_time"),&flag)&&
		flag,"Capabilities reports time setting");
	check(ipcbus_view_bool(ipcbus_view_get(value,"acknowledge_alarm"),
		&flag)&&!flag,"AcknowledgeAlarm is not advertised");
	check(ipcbus_view_int(ipcbus_view_get(value,"granularity_sec"),&number)&&number==1&&
		ipcbus_view_int(ipcbus_view_get(value,"range_min_sec"),&number)&&number==0&&
		ipcbus_view_int(ipcbus_view_get(value,"range_max_sec"),&number)&&
		number==(int64_t)UINT32_MAX&&
		ipcbus_view_int(ipcbus_view_get(value,"horizon_sec"),&number)&&number==0,
		"Capabilities reports alarm granularity, range, and horizon");
	if(!check(!get(path,"Alarm",&value),"read RTC Alarm"))goto out;
	check(ipcbus_view_get(value,"enabled").at&&
		ipcbus_view_get(value,"pending").at,"Alarm reports its state");
	test_alarm_read_error(path);
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"AlarmEvents",0,&subscription),
		"subscribe to alarm events");
	{
		unsigned enable_calls=0,set_calls=0;
		rtc_test_reset_alarm_calls();
		check(!set_alarm(conn,path,0,0,false),
			"SetAlarm disables the alarm without a deadline");
		rtc_test_alarm_calls(&enable_calls,&set_calls);
		check(enable_calls==1&&!set_calls,
			"ipcbus routes a deadline-less disable through alarm_enable");
	}
	uint64_t started=timer_read_milliseconds();
	check(!set_time(conn,path,epoch),"SetTime accepts the current time");
	check(!get(path,"Time",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),&number)&&
		number>=epoch&&number<=epoch+(int64_t)((timer_read_milliseconds()-started)/1000)+1,
		"SetTime keeps the requested epoch plus elapsed guest time");
	check(empty_call(conn,path,"SetTime")==EINVAL,
		"SetTime rejects an empty request");
	{
		timespec changed={.tv_sec=epoch,.tv_nsec=0};
		int64_t sequence=0;
		ipcbus_ksub*time_subscription=NULL;
		if(check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&time_subscription),
			"subscribe to RTC time changes")){
			changed.tv_sec=epoch+60;
			check(!syscall_time_set(&changed)&&!recv_changed(conn,&sequence),
				"a forward system clock change publishes an RTC notification");
			int64_t previous_sequence=sequence;
			changed.tv_sec=epoch;
			check(!syscall_time_set(&changed)&&!recv_changed(conn,&sequence)&&sequence>previous_sequence,
				"a backward system clock change publishes a new RTC notification");
			ipcbus_ksub_destroy(time_subscription);
		}
	}
	check(!set_alarm(conn,path,0,epoch,true),
		"SetAlarm disables the alarm");
	{
		rtc_publish_race race;
		int64_t generation;
		completion_init(&race.entered,"rtc-alarm-entered");
		completion_init(&race.release,"rtc-alarm-release");
		rtc_ipcbus_test_set_publish_hook(rtc_alarm_publish_hook,&race);
		rtc_ipcbus_alarm_notify(dev,0,NULL);
		check(!selftest_wait_completion(&race.entered),
			"RTC alarm publication reaches its worker");
		complete_all(&race.release);
		rtc_ipcbus_test_set_publish_hook(NULL,NULL);
		check(!recv_alarm(conn,&number,&generation,&flag),
			"an alarm delivery publishes a private event");
		rtc_ipcbus_test_flush_alarm();
		drain_alarm_events(conn);
	}
	test_alarm_lock_notify(dev,conn);
	test_set_time_notification(conn,path,epoch);
	test_ipcbus_alarm_generation(conn,dev);
	test_pl031_alarm_generation(dev);
	test_wake_notification(dev,conn);
	{
		rtc_publish_race race;
		rtc_worker notify={.dev=dev},remove={.dev=dev};
		completion_init(&race.entered,"rtc-publish-entered");
		completion_init(&race.release,"rtc-publish-release");
		completion_init(&notify.done,"rtc-notify-done");
		completion_init(&remove.done,"rtc-remove-done");
		if(subscription){
			ipcbus_ksub_destroy(subscription);
			subscription=NULL;
		}
		rtc_ipcbus_test_set_publish_hook(rtc_publish_pause_hook,&race);
		task*notifier=task_create_kernel_ex("rtc-notify",
			rtc_notify_worker,&notify,TASK_PRIORITY_DEFAULT,false);
		bool notifier_started=notifier&&!task_start(notifier);
		check(notifier_started&&
			!selftest_wait_completion(&race.entered),
			"hold an RTC notifier before its channel publication");
		task*remover=task_create_kernel_ex("rtc-remove",
			rtc_remove_worker,&remove,TASK_PRIORITY_DEFAULT,false);
		bool remover_started=remover&&!task_start(remover);
		check(remover_started&&
			wait_for_completion_timeout(&remove.done,5)!=0,
			"RTC unregister waits for the held notifier");
		if(notifier_started)complete_all(&race.release);
		if(notifier_started)task_join(notifier,NULL);
		else if(notifier)task_free(notifier);
		if(remover_started)task_join(remover,NULL);
		else if(remover)task_free(remover);
		rtc_ipcbus_test_set_publish_hook(NULL,NULL);
		check(notifier_started&&remover_started&&
			!selftest_wait_completion(&remove.done)&&
			!selftest_wait_completion(&notify.done),
			"RTC unregister drains the notifier before freeing channels");
		check(get(path,"Instance",&value)==ENOENT,
			"RTC unregister withdraws the old provider object");
		rtc_ipcbus_register(dev);
		int64_t replacement=0;
		if(!check(!get(path,"Instance",&value)&&
		   ipcbus_view_int(value,&replacement)&&replacement>rtc_instance,
		   "RTC rebind publishes a new provider instance"))goto out;
		check(set_time(conn,path,epoch)==ESTALE&&
			set_alarm(conn,path,0,epoch,true)==ESTALE,
			"RTC actions reject the rebind-stale instance");
		rtc_instance=replacement;
		check(!set_time(conn,path,epoch),
			"RTC actions accept the replacement instance");
	}
	log_info("IPCBUS RTC self test done: %u passed, %u failed",passed,failed);
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_rtc_time,"ipcbus-rtc",
	"IPCBUS RTC time and alarm state",rtc_selftest,SELFTEST_DEFAULT);
