/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "alarmd-selftest"
#include"../alarmd.h"
#include<errno.h>
#include<ipcbus.h>
#include<signal.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/timerfd.h>
#include<sys/timex.h>
#include<fcntl.h>
#include<unistd.h>

#define TEST_PATH "/test/alarmd"
#define TEST_CLIENT_PATH "/test/alarmd-client"
#define TEST_VALIDATE_PATH "/test/alarmd-validate"
#define TEST_STARTUP_PATH "/test/alarmd-startup"
#define TEST_RTC_PROCESS_PATH "/test/alarmd-rtc-process-2"
#define TEST_RTC_PATH "/test/rtc/alarm0"
#define TEST_RTC_STEP_FAIL_PATH "/test/alarmd-rtc-step-fail"
#define TEST_RTC_DELAYED_PATH "/test/rtc/alarm-delayed"
#define TEST_DELAYED_SERVICE_PATH "/test/alarmd-delayed"
#define TEST_STALE_SERVICE_PATH "/test/alarmd-stale-generation"
#define TEST_LOST_SERVICE_PATH "/test/alarmd-lost-changed"
#define TEST_PROPS_PATH "/test/alarmd-props"
#define TEST_BOOT_PATH "/test/alarmd-boot"
#define TEST_ALARM_LOST_SERVICE_PATH "/test/alarmd-alarm-lost"
#define TEST_RECOVER_SERVICE_PATH "/test/alarmd-recover"
#define TEST_HORIZON_SERVICE_PATH "/test/alarmd-horizon"
#define TEST_HORIZON_SERVICE_PATH "/test/alarmd-horizon"

static unsigned passed,failed;
static bool check(bool good,const char*message){
	if(good)passed++;else{failed++;printf("FAIL: %s\n",message);}
	return good;
}

static int test_method_call(
	int bus,const char*path,const char*name,
	const char*key1,int64_t value1,const char*key2,int64_t value2
);

typedef struct fake_rtc{
	bool enabled;
	bool pending;
	int set_error;
	int enable_error;
	int disable_error;
	bool enable_error_once;
	bool enable_write_then_error_once;
	int64_t unix_sec;
	int64_t time_offset;
	int64_t enable_offset_jump;
	int time_error;
	int time_error_call;
	int time_calls;
	int instance_prop;
	int alarm_prop;
	int alarm_events;
	int changed_events;
	int caps_prop;
	int time_prop;
	bool hardware_sent;
	bool auto_hardware;
	uint64_t generation;
}fake_rtc;

static int fake_set_calls;
static int fake_set_error_call;
static int fake_read_error_call;
static int fake_read_calls;
static int fake_read_error=0;
static int fake_set_error=0;
static int fake_cancel_calls;
static int fake_cancel_error_call;

static void reset_fake_backend(void){
	fake_set_calls=0;
	fake_set_error_call=0;
	fake_read_calls=0;
	fake_read_error_call=0;
	fake_read_error=0;
	fake_set_error=0;
	fake_cancel_calls=0;
	fake_cancel_error_call=0;
}

static int fake_set(void*opaque,bool enabled,int64_t unix_sec,
	uint64_t generation,uint64_t*applied){
	fake_rtc*rtc=opaque;
	fake_set_calls++;
	if(fake_set_error&&(!fake_set_error_call||fake_set_error_call==fake_set_calls))return fake_set_error;
	if(rtc->set_error)return rtc->set_error;
	if(!enabled&&rtc->disable_error)return rtc->disable_error;
	if(enabled&&rtc->enable_error_once){
		rtc->enable_error_once=false;
		return EIO;
	}
	if(enabled&&rtc->enable_write_then_error_once){
		rtc->enable_write_then_error_once=false;
		rtc->enabled=true,rtc->unix_sec=unix_sec;
		if(generation)rtc->generation=generation;
		else rtc->generation++;
		return EIO;
	}
	if(enabled&&rtc->enable_error)return rtc->enable_error;
	if(!enabled)rtc->pending=false;
	rtc->enabled=enabled,rtc->unix_sec=unix_sec;
	if(generation)rtc->generation=generation;
	else if(enabled)rtc->generation++;
	if(enabled&&rtc->enable_offset_jump){
		rtc->time_offset+=rtc->enable_offset_jump;
		rtc->enable_offset_jump=0;
	}
	if(applied)*applied=rtc->generation;
	return 0;
}
static int fake_read(void*opaque,bool*enabled,bool*pending,int64_t*unix_sec){
	fake_rtc*rtc=opaque;
	*enabled=rtc->enabled,*pending=rtc->pending,*unix_sec=rtc->unix_sec;
	if(fake_read_error_call&&fake_read_error_call==++fake_read_calls)return fake_read_error;
	return fake_read_error?fake_read_error:0;
}
static const alarmd_backend fake_backend={.set_alarm=fake_set,.read_alarm=fake_read};

static int fake_time(void*opaque,int64_t*unix_sec){
	fake_rtc*rtc=opaque;
	rtc->time_calls++;
	if(rtc->time_error&&(!rtc->time_error_call||
		rtc->time_error_call==rtc->time_calls))return rtc->time_error;
	*unix_sec=(int64_t)time(NULL)+rtc->time_offset;
	return 0;
}
static const alarmd_backend fake_time_backend={
	.set_alarm=fake_set,.read_alarm=fake_read,.read_time=fake_time
};

static void fake_time_reach(fake_rtc*rtc,int64_t unix_sec){
	rtc->time_offset=unix_sec-(int64_t)time(NULL);
}

static bool fake_wall_reach(int64_t unix_sec,struct timespec*original){
	struct timespec future={.tv_sec=unix_sec};
	return !clock_gettime(CLOCK_REALTIME,original)&&
		!clock_settime(CLOCK_REALTIME,&future);
}

static int fake_set_cancel(void*opaque,bool enabled,int64_t unix_sec,
	uint64_t generation,uint64_t*applied){
	fake_cancel_calls++;
	if(fake_cancel_error_call&&fake_cancel_error_call==fake_cancel_calls)
		return EIO;
	return fake_set(opaque,enabled,unix_sec,generation,applied);
}

static const alarmd_backend fake_cancel_backend={
	.set_alarm=fake_set_cancel,.read_alarm=fake_read
};

static int32_t rtc_set_alarm(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	fake_rtc*rtc=userdata;
	int64_t enabled,generation=0;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"enabled"),&enabled)||
		(enabled!=0&&enabled!=1))
		return -EINVAL;
	ipcbus_view_int(ipcbus_view_get(message->value,"unix_sec"),&rtc->unix_sec);
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"generation"),&generation);
	rtc->enabled=enabled;
	if(generation>0)rtc->generation=(uint64_t)generation;
	else if(rtc->enabled&&!rtc->generation)rtc->generation=1;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,(int64_t)rtc->generation);
	ipcbus_write_map_end(&writer);
	int32_t r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static void test_fake_backend(void){
	fake_rtc rtc={0};
	alarmd_service service;
	alarmd_service_config config={
			.path=TEST_CLIENT_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,"service opens");
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"wake");
	strcpy(alarm.label,"Wake up");
	alarm.owner_uid=0;
	check(alarmd_service_set(&service,&alarm)==0&&service.count==1&&rtc.enabled&&
		rtc.unix_sec==alarm.unix_sec,"set programs the backend");
	size_t count=0;
	alarmd_alarm items[2];
	check(alarmd_service_list(&service,items,2,&count)==0&&count==1&&!strcmp(items[0].name,"wake"),"list returns the alarm");
	int cancel_result=alarmd_service_cancel(&service,items[0].id);
	check(cancel_result==0&&service.count==0&&!rtc.enabled,"cancel clears the backend");
	check(alarmd_service_destroy(&service)==0,"service closes");
}

typedef struct test_events{
	unsigned count;
	uint64_t id;
}test_events;

static void test_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	test_events*events=userdata;
	int64_t id;
	(void)bus,(void)subscription;
	if(message->type!=IPCBUS_MSG_EVENT||
		!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id))return;
	events->count++;
	events->id=(uint64_t)id;
}

static void test_client_api(void){
	fake_rtc rtc={0};
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_CLIENT_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int client=ipcbus_create();
	test_events events={0};
	int subscription=-1;
	uint64_t id=0;
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	size_t count=0;
	strcpy(alarm.name,"client");
	strcpy(alarm.label,"Client alarm");
	alarm.owner_uid=0;
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,"service opens for client API");
	check(client>=0&&(subscription=alarmd_client_watch(client,TEST_CLIENT_PATH,test_event,&events))>=0,"client subscribes to events");
	int set_call=alarmd_client_set_async(client,TEST_CLIENT_PATH,&alarm,&id);
	check(set_call>=0,"client starts setting an alarm");
	for(unsigned i=0;i<100&&id==0;i++){
		(void)alarmd_service_step(&service,5);
		(void)ipcbus_poll(client,0);
	}
	check(id!=0&&service.count==1&&rtc.enabled,"client sets an alarm");
	alarmd_alarm listed={0};
	check(alarmd_client_list(client,TEST_CLIENT_PATH,&listed,1,&count)==0&&
		count==1&&listed.id==id,"client reads the Alarms property");
	int cancel_call=alarmd_client_cancel_async(client,TEST_CLIENT_PATH,id);
	check(cancel_call>=0,"client starts cancelling the alarm");
	for(unsigned i=0;i<100&&service.count;i++){
		(void)alarmd_service_step(&service,5);
		(void)ipcbus_poll(client,0);
	}
	check(service.count==0&&!rtc.enabled,"client cancels the alarm");
	id=0;
	int fired_call=alarmd_client_set_async(client,TEST_CLIENT_PATH,&alarm,&id);
	check(fired_call>=0,"client starts a second alarm");
	for(unsigned i=0;i<100&&id==0;i++){
		(void)alarmd_service_step(&service,5);
		(void)ipcbus_poll(client,0);
	}
	rtc.enabled=false;
	service.alarms[0].unix_sec=0;
	service.rtc_armed=true;service.rtc_deadline=0;
	rtc.unix_sec=0;
	rtc.pending=true;
	fake_read_error=0;fake_set_error=0;service.pending_error=0;
	check(alarmd_service_tick(&service)==0&&service.count==0,"client event removes the fired alarm");
	for(unsigned i=0;i<100&&events.count==0;i++){
		(void)alarmd_service_step(&service,5);
		(void)ipcbus_poll(client,5);
	}
	errno=0;
	check(alarmd_service_cancel(&service,id)==ENOENT,"client sees a missing alarm");
	check(events.count==1&&events.id==id,"event channel delivers the fired alarm");
	if(subscription>=0)ipcbus_close(subscription);
	if(client>=0)ipcbus_destroy(client);
	check(alarmd_service_destroy(&service)==0,"service closes after client API");
}

static void test_cross_uid_event_denied(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_CLIENT_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	if(!check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"permission test service opens"))return;
	pid_t child=fork();
	if(child==0){
		if(setgid(65534)||setuid(65534))_exit(2);
		int client=ipcbus_create();
		if(client<0)_exit(3);
		test_events events={0};
		if(alarmd_client_watch(client,TEST_CLIENT_PATH,test_event,&events)>=0||errno!=EACCES)_exit(4);
		alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="denied"};
		size_t count=0;
		ipcbus_set_timeout(client,100);
		if(alarmd_client_set(client,TEST_CLIENT_PATH,&alarm,NULL)>=0||errno!=EACCES)_exit(5);
		if(alarmd_client_cancel(client,TEST_CLIENT_PATH,1)>=0||errno!=EACCES)_exit(6);
		if(alarmd_client_list(client,TEST_CLIENT_PATH,&alarm,1,&count)>=0||errno!=EACCES)_exit(7);
		ipcbus_destroy(client);
		_exit(0);
	}
	int status=0;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"cross-uid calls and subscriptions are denied");
	check(alarmd_service_destroy(&service)==0,"event permission service closes");
}

static void test_two_alarm_consecutive_ticks(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm first={.unix_sec=time(NULL)+60,.owner_uid=6};
	alarmd_alarm second={.unix_sec=time(NULL)+120,.owner_uid=7};
	strcpy(first.name,"first");
	strcpy(second.name,"second");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"consecutive tick service opens");
	check(alarmd_service_set(&service,&first)==0&&alarmd_service_set(&service,&second)==0,
		"two alarms are queued");
	rtc.pending=false;
	service.alarms[0].unix_sec=0;
	service.rtc_armed=true;service.rtc_deadline=0;
	rtc.unix_sec=0;
	rtc.pending=true;
	check(alarmd_service_tick(&service)==0&&service.count==1&&rtc.unix_sec==second.unix_sec,
		"first elapsed alarm fires and reprograms the second");
	check(!rtc.pending,"RTC pending latch clears before rearm");
	check(alarmd_service_tick(&service)==0&&service.count==1,
		"second future alarm survives a consecutive stale-pending tick");
	check(alarmd_service_destroy(&service)==0,"consecutive tick service closes");
}

static void test_rollback_same_deadline(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm existing={.unix_sec=time(NULL)+60,.owner_uid=4};
	alarmd_alarm replacement={.unix_sec=existing.unix_sec,.owner_uid=5};
	strcpy(existing.name,"existing");
	strcpy(replacement.name,"replacement");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"rollback service opens");
	check(alarmd_service_set(&service,&existing)==0&&rtc.unix_sec==existing.unix_sec,
		"rollback baseline is programmed");
	uint64_t existing_id=service.alarms[0].id;
	rtc.set_error=EIO;
	check(alarmd_service_set(&service,&replacement)==EIO,
		"same-deadline RTC failure is reported");
	check(service.count==1&&service.alarms[0].id==existing_id&&rtc.unix_sec==existing.unix_sec,
		"same-deadline rollback preserves the original alarm");
	rtc.set_error=0;
	check(alarmd_service_cancel(&service,existing_id)==0,
		"rollback baseline is cancelled");
	check(alarmd_service_destroy(&service)==0,"rollback service closes");
}

static void test_earlier_rollback(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm later={.unix_sec=time(NULL)+300,.owner_uid=4},earlier={.unix_sec=time(NULL)+120,.owner_uid=5};
	strcpy(later.name,"later");strcpy(earlier.name,"earlier");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"earlier rollback service opens");
	check(alarmd_service_set(&service,&later)==0,"later baseline is programmed");
	fake_set_error=EIO;fake_set_error_call=1;fake_set_calls=0;
	int r=alarmd_service_set(&service,&earlier);
	fake_set_error_call=0;fake_set_calls=0;fake_set_error=0;
	check(r==EIO&&service.count==1&&service.alarms[0].unix_sec==later.unix_sec&&rtc.enabled&&rtc.unix_sec==service.alarms[0].unix_sec,
		"earlier rollback preserves the original alarm");
	check(alarmd_service_destroy(&service)==0,"earlier rollback service closes");
}

static void test_cancel_transaction(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm first={.unix_sec=time(NULL)+60,.owner_uid=6},second={.unix_sec=time(NULL)+120,.owner_uid=7};
	strcpy(first.name,"first");strcpy(second.name,"second");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"cancel transaction service opens");
	check(alarmd_service_set(&service,&first)==0&&alarmd_service_set(&service,&second)==0,
		"cancel transaction baseline is programmed");
	fake_set_error=EIO;fake_set_error_call=1;fake_set_calls=0;
	int r=alarmd_service_cancel(&service,service.alarms[0].id);
	fake_set_error_call=0;fake_set_calls=0;fake_set_error=0;
	check(r==EIO&&service.count==2&&service.alarms[0].unix_sec==first.unix_sec&&rtc.enabled&&rtc.unix_sec==first.unix_sec,
		"cancel transaction restores the original alarm");
	check(alarmd_service_destroy(&service)==0,"cancel transaction service closes");
}

static void test_cancel_failure_state(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/cancel-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_cancel_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"cancel-existing");
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0&&alarmd_service_set(&service,&alarm)==0,
		"cancel failure service opens");
	fake_cancel_calls=0;fake_cancel_error_call=1;
	check(alarmd_service_cancel(&service,service.alarms[0].id)==EIO&&service.count==1,
		"cancel rollback failure is reported");
	fake_cancel_error_call=0;
	check(alarmd_service_cancel(&service,service.alarms[0].id)==0&&service.count==0,
		"queue survives a failed cancel and remains cancellable");
	check(alarmd_service_destroy(&service)==0&&alarmd_service_clear_state(path)==0,
		"cancel failure service cleans up");
}

static void test_error_latch(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"latch");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"error latch service opens");
	check(alarmd_service_set(&service,&alarm)==0,"error latch baseline is programmed");
	fake_read_error=EIO;
	check(alarmd_service_report_error(&service,fake_read(&rtc,&rtc.enabled,&rtc.pending,&rtc.unix_sec))==EIO,
		"error latch records an event read failure");
	check(alarmd_service_report_error(&service,0)==EIO,
		"successful event processing cannot clear a latched error");
	fake_read_error=0;fake_read_error_call=0;fake_read_calls=0;
	check(alarmd_service_consume_error(&service)==EIO&&service.pending_error==0,
		"error latch is consumed explicitly");
	check(alarmd_service_destroy(&service)==0,"error latch service closes");
}

static int alarm_event_for_test(alarmd_service*service,int64_t unix_sec){
	return alarmd_service_alarm_event(service,unix_sec,service->rtc_generation);
}

static void test_reprogram_rollback(void){
	fake_rtc rtc;
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm;
	int r;
	int64_t hardware;
	struct timespec original={0};
	bool wall_stepped=false;

	memset(&rtc,0,sizeof(rtc));
	memset(&service,0,sizeof(service));
	alarm=(alarmd_alarm){.unix_sec=time(NULL)+60,.name="rollback-time"};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&alarm)==0,
		"time-read rollback service arms");
	hardware=rtc.unix_sec;
	rtc.time_error=EIO;
	r=alarmd_service_clock_changed(&service);
	check(r==EIO&&service.count==1&&service.rtc_armed&&service.rtc_deadline==alarm.unix_sec&&
		rtc.enabled&&rtc.unix_sec==hardware,
		"a failed RTC time read keeps the old wake alarm armed");
	alarmd_service_destroy(&service);

	memset(&rtc,0,sizeof(rtc));
	memset(&service,0,sizeof(service));
	alarm=(alarmd_alarm){.unix_sec=time(NULL)+60,.name="rollback-disable"};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&alarm)==0,
		"disable rollback service arms");
	hardware=rtc.unix_sec;
	rtc.disable_error=EIO;
	wall_stepped=fake_wall_reach(hardware,&original);
	check(wall_stepped,"advance realtime to the failed-disarm deadline");
	if(wall_stepped)fake_time_reach(&rtc,hardware);
	r=alarm_event_for_test(&service,hardware);
	check(r==EIO&&service.count==0&&!service.rtc_armed&&service.rtc_need_reprogram&&
		!service.rtc_deadline&&!service.rtc_generation&&
		rtc.enabled&&rtc.unix_sec==hardware,
		"a failed empty disarm never re-arms the fired alarm");
	alarmd_service_destroy(&service);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
	wall_stepped=false;

	memset(&rtc,0,sizeof(rtc));
	memset(&service,0,sizeof(service));
	alarm=(alarmd_alarm){.unix_sec=time(NULL)+60,.name="rollback-enable"};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&alarm)==0,
		"enable rollback service arms");
	hardware=rtc.unix_sec;
	rtc.enable_error_once=true;
	r=alarmd_service_clock_changed(&service);
	check(r==EIO&&service.count==1&&service.rtc_armed&&service.rtc_deadline==alarm.unix_sec&&
		rtc.enabled&&rtc.unix_sec==hardware,
		"a failed rearm restores the previous hardware deadline");
	alarmd_service_destroy(&service);

	memset(&rtc,0,sizeof(rtc));
	memset(&service,0,sizeof(service));
	alarm=(alarmd_alarm){.unix_sec=time(NULL)+60,.name="partial-enable"};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&alarm)==0,
		"partial enable service arms");
	(void)service.backend->set_alarm(service.backend_opaque,false,0,0,NULL);
	service.rtc_armed=false;
	service.rtc_deadline=0;
	service.rtc_hw_deadline=0;
	service.rtc_generation=0;
	rtc.enable_write_then_error_once=true;
	r=alarmd_service_clock_changed(&service);
	check(r==EIO&&service.count==1&&!rtc.enabled&&!service.rtc_armed&&
		service.rtc_need_reprogram&&!service.rtc_deadline&&!service.rtc_generation,
		"a partial enable failure is disarmed instead of leaving an orphan");
	alarmd_service_destroy(&service);

	memset(&rtc,0,sizeof(rtc));
	memset(&service,0,sizeof(service));
	alarmd_alarm first={.unix_sec=time(NULL)+60,.name="event-first"};
	alarmd_alarm second={.unix_sec=time(NULL)+120,.name="event-second"};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&first)==0&&alarmd_service_set(&service,&second)==0,
		"alarm-event rollback service arms");
	hardware=rtc.unix_sec;
	wall_stepped=fake_wall_reach(hardware,&original);
	check(wall_stepped,"advance realtime to the first alarm-event deadline");
	if(wall_stepped)fake_time_reach(&rtc,hardware);
	rtc.time_calls=0;
	rtc.time_error=EIO;
	rtc.time_error_call=2;
	r=alarm_event_for_test(&service,hardware);
	check(r==EIO&&service.count==1&&service.alarms[0].unix_sec==second.unix_sec&&
		!service.rtc_armed&&service.rtc_need_reprogram&&!service.rtc_deadline&&
		!rtc.enabled,
		"an alarm event disarms after failing to arm the next deadline");
	alarmd_service_destroy(&service);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static void test_clock_realign(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"clock");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"clock realign service opens");
	check(alarmd_service_set(&service,&alarm)==0&&service.rtc_armed&&service.rtc_deadline==alarm.unix_sec,
		"clock realign baseline is armed");
	check(alarmd_service_clock_changed(&service)==0&&service.rtc_armed&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"clock change re-arms the absolute deadline");
	check(alarmd_service_destroy(&service)==0,"clock realign service closes");
}

static void test_restart_recovery(void){
	fake_rtc rtc={0};
	alarmd_service first={0},second={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path="/tmp/alarmd-selftest/state"
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.owner_uid=8};
	strcpy(alarm.name,"persisted");strcpy(alarm.label,"Label");
	check(alarmd_service_clear_state(config.state_path)==0&&
		alarmd_service_init(&first,&config)==0&&alarmd_service_open(&first)==0,
		"restart service opens");
	check(alarmd_service_set(&first,&alarm)==0&&alarmd_service_save_state(&first,config.state_path)==0,
		"restart service persists the accepted alarm");
	check(alarmd_service_destroy(&first)==0&&alarmd_service_init(&second,&config)==0&&
		alarmd_service_open(&second)==0,"restarted service opens");
	struct stat state_stat;
	check(stat(config.state_path,&state_stat)==0&&(state_stat.st_mode&0777)==0600,
		"state file is private");
	check(access(config.state_path,R_OK)==0&&access("/tmp/alarmd-selftest/state.bad",F_OK)!=0,
		"state file is readable and valid");
	check(second.count==1&&second.alarms[0].unix_sec==alarm.unix_sec&&
		rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"restart restores and re-arms the accepted alarm");
	check(alarmd_service_destroy(&second)==0&&alarmd_service_clear_state(config.state_path)==0,
		"restart recovery cleans up");
}

static void test_state_format(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/format-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm empty_label={.unix_sec=time(NULL)+60,.owner_uid=8};
	strcpy(empty_label.name,"empty-label");
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0,"state format service opens");
	check(alarmd_service_set(&service,&empty_label)==0&&alarmd_service_destroy(&service)==0,
		"empty label can be saved");
	alarmd_service restarted={0};
	check(alarmd_service_init(&restarted,&config)==0&&alarmd_service_open(&restarted)==0&&
		restarted.count==1&&!strcmp(restarted.alarms[0].label,""),"empty label round-trips");
	alarmd_alarm bad_name={.unix_sec=time(NULL)+60,.owner_uid=8};
	strcpy(bad_name.name,"tab\tname");
	check(alarmd_service_set(&restarted,&bad_name)==EINVAL&&restarted.count==1,
		"tab in a name is rejected");
	alarmd_alarm bad_label={.unix_sec=time(NULL)+61,.owner_uid=8};
	strcpy(bad_label.name,"newline");
	strcpy(bad_label.label,"line\nbreak");
	check(alarmd_service_set(&restarted,&bad_label)==EINVAL&&restarted.count==1,
		"newline in a label is rejected");
	check(alarmd_service_destroy(&restarted)==0&&alarmd_service_clear_state(path)==0,
		"state format cleanup");
}

static void test_restart_recovery_rtc_rearm(void){
	fake_rtc rtc={.enabled=true,.unix_sec=12345};
	alarmd_service first={0},second={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path="/tmp/alarmd-selftest/rearm-state"
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.owner_uid=9};
	strcpy(alarm.name,"rearmed");strcpy(alarm.label,"Rearmed");
	check(alarmd_service_clear_state(config.state_path)==0&&
		alarmd_service_init(&first,&config)==0&&alarmd_service_open(&first)==0,
		"RTC rearm service opens");
	check(alarmd_service_set(&first,&alarm)==0&&alarmd_service_save_state(&first,config.state_path)==0,
		"RTC rearm service saves the alarm");
	rtc.enabled=false;rtc.unix_sec=0;first.rtc_armed=false;first.rtc_deadline=0;
	check(alarmd_service_destroy(&first)==0&&alarmd_service_init(&second,&config)==0&&
		alarmd_service_open(&second)==0,"RTC rearm service restarts");
	check(second.count==1&&second.rtc_armed&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"restart re-arms the restored RTC alarm");
	check(alarmd_service_destroy(&second)==0&&alarmd_service_clear_state(config.state_path)==0,
		"RTC rearm recovery cleans up");
}

static void test_restart_arm_generation(void){
	fake_rtc rtc={0};
	alarmd_service first={0},second={0};
	const char*path="/tmp/alarmd-selftest/arm-generation-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+120,.owner_uid=10};
	strcpy(alarm.name,"boot-nonce");
	reset_fake_backend();
	if(!check(alarmd_service_clear_state(path)==0&&
		alarmd_service_init(&first,&config)==0&&alarmd_service_open(&first)==0&&
		alarmd_service_set(&first,&alarm)==0,
		"boot nonce service survives restart setup"))goto out;
	uint64_t old_generation=first.rtc_generation;
	int64_t old_hardware=first.rtc_hw_deadline;
	check(alarmd_service_destroy(&first)==0&&
		alarmd_service_init(&second,&config)==0&&alarmd_service_open(&second)==0,
		"alarmd restarts with persisted queue state");
	check(second.count==1&&second.rtc_armed&&second.rtc_generation&&
		second.rtc_generation!=old_generation,
		"a restarted daemon uses a new boot arm generation");
	check(!alarmd_service_alarm_event(&second,old_hardware,old_generation)&&
		second.count==1&&second.rtc_armed,
		"a pre-restart IRQ cannot consume the rearmed alarm");
out:
	check(alarmd_service_destroy(&second)==0&&alarmd_service_clear_state(path)==0,
		"boot nonce restart cleanup");
}

static void test_restart_recovery_state(void){
	fake_rtc rtc={0};
	alarmd_service first={0},second={0};
	const char*path="/tmp/alarmd-selftest/restart-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"persisted");
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&first,&config)==0&&
		alarmd_service_open(&first)==0&&alarmd_service_set(&first,&alarm)==0,
		"restart state service opens and accepts an alarm");
	check(alarmd_service_destroy(&first)==0&&alarmd_service_init(&second,&config)==0&&
		alarmd_service_open(&second)==0,"restart state service restarts");
	check(second.count==1&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"restart recovery re-arms the persisted alarm");
	check(alarmd_service_destroy(&second)==0&&alarmd_service_clear_state(path)==0,
		"restart state service cleans up");
}

static void test_rollback_failure_state(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/rollback-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"existing");
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0&&alarmd_service_set(&service,&alarm)==0,
		"rollback state service opens");
	alarmd_alarm earlier={.unix_sec=alarm.unix_sec-30,.name="earlier"};
	uint64_t original_id=service.alarms[0].id;
	rtc.enable_error=EIO;
	check(alarmd_service_set(&service,&earlier)==EIO&&service.count==1&&
		service.alarms[0].id==original_id&&!rtc.enabled&&!service.rtc_armed&&
		service.rtc_need_reprogram&&!service.rtc_deadline&&
		service.retry_ms&&!service.pending_error,
		"failed Set rollback disables the RTC and marks it for repair");
	rtc.enable_error=0;
	check(alarmd_service_step(&service,0)==0&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec&&
		service.rtc_armed,
		"idle step repairs the disarmed RTC");
	alarmd_alarm later={.unix_sec=alarm.unix_sec+30,.name="later"};
	check(alarmd_service_set(&service,&later)==0,"second rollback alarm is accepted");
	rtc.enable_error=EIO;
	check(alarmd_service_cancel(&service,original_id)==EIO&&service.count==2&&
		service.alarms[0].id==original_id&&!rtc.enabled&&!service.rtc_armed&&
		service.rtc_need_reprogram&&!service.rtc_deadline&&
		service.retry_ms&&!service.pending_error,
		"failed Cancel rollback disables the RTC and marks it for repair");
	rtc.enable_error=0;
	check(alarmd_service_cancel(&service,original_id)==0&&service.count==1,
		"rollback state alarm remains cancellable");
	check(alarmd_service_destroy(&service)==0&&alarmd_service_clear_state(path)==0,
		"rollback state service cleans up");
}

static void test_fired_state_recovery(void){
	reset_fake_backend();
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/fired-state";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"fired");
	fake_read_error=0;fake_set_error=0;fake_set_error_call=0;fake_set_calls=0;
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0&&alarmd_service_set(&service,&alarm)==0,
		"fired state service opens");
	service.alarms[0].unix_sec=0;
	check(alarmd_service_tick(&service)==0&&service.count==0,"fired alarm is removed");
	check(access("/tmp/alarmd-selftest/fired-state.bad",F_OK)!=0,
		"valid state remains available after a fired alarm");
	alarmd_service snapshot;
	check(alarmd_service_init(&snapshot,&config)==0&&
		alarmd_service_load_state(&snapshot,path)==0&&snapshot.count==0,
		"last fired alarm is removed from the saved queue before shutdown");
	alarmd_service_destroy(&snapshot);
	check(alarmd_service_destroy(&service)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0&&service.count==0,"fired alarm does not revive");
	check(alarmd_service_destroy(&service)==0&&alarmd_service_clear_state(path)==0,
		"fired state service cleans up");
}

static void test_overdue_batch(void){
	reset_fake_backend();
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm first={.unix_sec=time(NULL)+60},second={.unix_sec=time(NULL)+120};
	strcpy(first.name,"first");strcpy(second.name,"second");
	fake_read_error=0;fake_set_error=0;fake_set_error_call=0;fake_set_calls=0;
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		alarmd_service_set(&service,&first)==0&&alarmd_service_set(&service,&second)==0,
		"overdue batch service opens");
	service.alarms[0].unix_sec=0;service.alarms[1].unix_sec=0;
	service.rtc_armed=true;service.rtc_deadline=0;
	rtc.unix_sec=service.alarms[0].unix_sec;
	fake_read_error=0;fake_read_error_call=0;fake_read_calls=0;
	fake_set_error=0;fake_set_error_call=0;fake_set_calls=0;
	service.pending_error=0;
	check(alarmd_service_tick(&service)==0&&service.count==0,
		"one tick drains every overdue alarm");
	check(!rtc.enabled,"no overdue deadline is programmed");
	check(alarmd_service_destroy(&service)==0,"overdue batch service closes");
}

static void test_bad_state_recovery(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/bad-state";
	fake_read_error=0;fake_set_error=0;fake_set_error_call=0;fake_set_calls=0;
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0,"bad state service opens");
	check(alarmd_service_destroy(&service)==0,"bad state first service closes");
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&(write(fd,"bad\n",4)==4)&&close(fd)==0,"bad state is written");
	check(alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0,"bad state is recovered");
	check(service.count==0&&access(path,F_OK)!=0&&
		access("/tmp/alarmd-selftest/bad-state.bad",F_OK)==0,
		"bad state is quarantined and daemon starts empty");
	check(alarmd_service_destroy(&service)==0&&alarmd_service_clear_state(path)==0,
		"bad state service cleans up");
	const char*bad_records[]={
		"ALARM1 9 10 9\n",
		"ALARM1 2 3 2\n1 0 60 0 1\tfirst\t\n1 0 120 0 2\tsecond\t\n",
		"ALARM1 1 1 1\n1 0 60 0 1\tfirst\t\n",
		"ALARM1 2 3 2\n1 0 120 0 1\tfirst\t\n2 0 60 0 2\tsecond\t\n",
		"ALARM1 0 1 0\ntrailing data\n",
		"ALARM1 1 2 1\n1 0 60 0 1\tfirst\t",
	};
	for(size_t index=0;index<sizeof(bad_records)/sizeof(*bad_records);index++){
		size_t length=strlen(bad_records[index]);
		fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
		if(!check(fd>=0,"open a malformed state fixture"))break;
		ssize_t written=write(fd,bad_records[index],length);
		close(fd);
		check(written==(ssize_t)length&&alarmd_service_load_state(&service,path)==EBADMSG&&
			service.count==0,"reject malformed state without changing the queue");
	}
	unlink(path);
	unlink("/tmp/alarmd-selftest/bad-state.bad");
}

static void test_state_transactions(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	const char*path="/tmp/alarmd-selftest/transaction";
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="existing"};
	if(!check(alarmd_service_clear_state(path)==0&&alarmd_service_init(&service,&config)==0&&
		alarmd_service_open(&service)==0&&alarmd_service_set(&service,&alarm)==0,
		"state transaction has a committed alarm"))return;
	int previous=open(path,O_RDONLY);
	uint64_t id=service.alarms[0].id;
	service.state_path="/tmp/alarmd-selftest/transaction/unwritable";
	check(alarmd_service_cancel(&service,id)==ENOTDIR&&service.count==1&&
		rtc.enabled&&rtc.unix_sec==alarm.unix_sec,"state write failure rolls back Cancel");
	alarmd_alarm earlier={.unix_sec=alarm.unix_sec-30,.name="earlier"};
	check(alarmd_service_set(&service,&earlier)==ENOTDIR&&service.count==1&&
		service.alarms[0].id==id&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"state write failure rolls back Set");
	service.state_path=path;
	check(alarmd_service_cancel(&service,id)==0,"direct Cancel saves its change");
	struct stat old_state,new_state;
	check(previous>=0&&fstat(previous,&old_state)==0&&stat(path,&new_state)==0&&
		old_state.st_ino!=new_state.st_ino&&old_state.st_size>new_state.st_size&&
		(new_state.st_mode&0777)==0600,"atomic state replacement preserves the old open file");
	if(previous>=0)close(previous);
	alarmd_service_destroy(&service);
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0&&
		!service.count&&!rtc.enabled,"restarting after direct Cancel loads an empty queue");
	alarmd_service_destroy(&service);
	unlink(path);
}

static void test_method_modes(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int client=-1;
	ipcbus_result missing={0};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"method mode service opens");
	mode_t mode=0;
	check(ipcbus_get_perm(service.set_method,NULL,NULL,&mode,NULL,NULL)==0&&mode==0600,
		"Set is root-only");
	check(ipcbus_get_perm(service.cancel_method,NULL,NULL,&mode,NULL,NULL)==0&&mode==0600,
		"Cancel is root-only");
	check(ipcbus_get_perm(service.alarms_property,NULL,NULL,&mode,NULL,NULL)==0&&mode==0600,
		"Alarms is root-only");
	check(ipcbus_get_perm(service.capabilities_property,NULL,NULL,&mode,NULL,NULL)==0&&
		mode==0444,"Capabilities is readable");
	check(ipcbus_get_perm(service.events,NULL,NULL,&mode,NULL,NULL)==0&&mode==0400,
		"Events is root-only");
	client=ipcbus_create();
	check(client>=0&&ipcbus_call_method(client,service.path,"List",NULL,&missing)<0,
		"List method is not part of the service ABI");
	if(client>=0)ipcbus_result_release(client,&missing);
	if(client>=0)ipcbus_destroy(client);
	check(alarmd_service_open(&service)==EEXIST,"method mode service is root-only");
	check(alarmd_service_destroy(&service)==0,"method mode service closes");
}

static void test_event_read_error(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"read-error");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"read error service opens");
	check(alarmd_service_set(&service,&alarm)==0,"read error alarm is queued");
	fake_read_error=EIO;
	errno=0;
	check(alarmd_service_step(&service,0)>=0&&service.running&&service.count==1&&
		service.retry_ms&&!service.pending_error,
		"a transient RTC read error schedules a retry without stopping the daemon");
	fake_read_error=0;
	for(unsigned i=0;i<100&&service.retry_ms;i++)
		(void)alarmd_service_step(&service,5);
	check(!service.retry_ms&&service.rtc_armed&&rtc.enabled&&rtc.unix_sec==alarm.unix_sec,
		"the retry reprograms the RTC alarm");
	check(alarmd_service_destroy(&service)==0,"read error service closes");
}

static void test_rtc_backend(void){
	fake_rtc rtc={.enabled=true,.unix_sec=999};
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,"service initializes");
	check(!rtc.enabled,"a new boot with no state clears an orphan RTC alarm");
	uint64_t applied=0;
	check(service.backend&&service.backend->set_alarm(service.backend_opaque,true,4242,7,&applied)==0&&
		rtc.enabled&&rtc.unix_sec==4242&&applied==7,"RTC set forwards the alarm");
	bool enabled=false,pending=false;int64_t unix_sec=0;
	check(service.backend&&
		service.backend->read_alarm(service.backend_opaque,&enabled,&pending,&unix_sec)==0&&
		enabled&&unix_sec==4242,"RTC read returns state");
	check(alarmd_service_destroy(&service)==0,"service closes after RTC backend");
}

static void test_invalid_requests(void){
	fake_rtc rtc={0};
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,"service opens for validation");
	alarmd_alarm alarm={.unix_sec=time(NULL)};
	strcpy(alarm.name,"bad");
	check(alarmd_service_set(&service,&alarm)==EINVAL&&service.count==0,"past time is rejected");
	alarm.unix_sec=ALARMD_RTC_MAX_SEC+1;
	check(alarmd_service_set(&service,&alarm)==ERANGE&&service.count==0,"out-of-range time is rejected");
	time_t now=time(NULL);
	alarm.unix_sec=(int64_t)now+60;
	check(alarmd_service_set(&service,&alarm)==0,"one alarm is accepted");
	for(unsigned index=1;index<ALARMD_ALARMS;index++){
		alarm.unix_sec=(int64_t)time(NULL)+60+index;
		check(alarmd_service_set(&service,&alarm)==0,"quota alarms are accepted");
	}
	alarm.unix_sec=(int64_t)time(NULL)+120;
	check(alarmd_service_set(&service,&alarm)==ENOSPC,"the alarm limit is enforced");
	check(alarmd_service_cancel(&service,999)==ENOENT,"unknown ids are rejected");
	check(alarmd_service_destroy(&service)==0,"service closes");
}

static void test_schedule_rules(void){
	reset_fake_backend();
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm later={.unix_sec=time(NULL)+120,.owner_uid=1},earlier={
		.unix_sec=time(NULL)+60,.owner_uid=2
	};
	strcpy(later.name,"later"),strcpy(earlier.name,"earlier");
	fake_read_error=0;
	fake_set_error=0;
	fake_set_error_call=0;
	fake_set_calls=0;
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"schedule service opens");
	check(alarmd_service_set(&service,&later)==0&&rtc.unix_sec==later.unix_sec,
		"earliest queued alarm is programmed");
	check(alarmd_service_set(&service,&earlier)==0&&rtc.unix_sec==earlier.unix_sec,
		"sorting reprograms the RTC to the new earliest alarm");
	alarmd_alarm items[2];
	size_t count=0;
	check(alarmd_service_list(&service,items,2,&count)==0&&count==2,
		"schedule lists both alarms");
	uint64_t later_id=0;
	for(size_t index=0;index<count;index++)
		if(!strcmp(items[index].name,"later"))later_id=items[index].id;
	check(later_id!=0&&alarmd_service_cancel(&service,later_id)==0&&
		service.count==1&&rtc.unix_sec==earlier.unix_sec,
		"cancelling a queued alarm leaves the RTC");
	alarmd_alarm queued={.unix_sec=time(NULL)+180,.owner_uid=3};
	strcpy(queued.name,"queued");
	check(alarmd_service_set(&service,&queued)==0&&rtc.unix_sec==earlier.unix_sec,
		"the earliest alarm remains programmed");
	alarmd_alarm remaining[1];
	size_t remaining_count=0;
	check(alarmd_service_list(&service,remaining,1,&remaining_count)==0&&remaining_count==1,
		"the active alarm is still queued");
	service.rtc_armed=false;service.rtc_deadline=0;
	rtc.enabled=false;
	rtc.unix_sec=0;
	rtc.pending=true;
	check(alarmd_service_tick(&service)==0&&service.count==2&&
		rtc.enabled&&rtc.unix_sec==service.alarms[0].unix_sec,
		"pending alone does not fire a future deadline");
	rtc.pending=false;
	rtc.unix_sec=0;
	service.alarms[0].unix_sec=0;
	service.rtc_armed=true;service.rtc_deadline=0;
	check(alarmd_service_tick(&service)==0&&service.count==1&&
		rtc.enabled&&rtc.unix_sec==service.alarms[0].unix_sec,
		"an elapsed deadline fires the alarm");
	rtc.enabled=false;
	rtc.pending=true;
	rtc.unix_sec=0;
	check(alarmd_service_tick(&service)==0&&service.count==1&&
		rtc.enabled&&rtc.unix_sec==service.alarms[0].unix_sec,
		"a cleared pending latch does not fire the next alarm");
	check(alarmd_service_destroy(&service)==0,"schedule service closes");
}

static void test_pending_latch_clear(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	int client=ipcbus_create(),watch=-1;
	alarmd_alarm first={.unix_sec=time(NULL)+60,.name="pending-first"};
	alarmd_alarm second={.unix_sec=time(NULL)+120,.name="pending-second"};
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service),
		"pending latch service opens"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0&&!alarmd_service_set(&service,&first)&&
		!alarmd_service_set(&service,&second),
		"pending latch alarms are armed"))goto out;
	rtc.pending=true;
	check(alarmd_service_clock_changed(&service)==0&&service.count==2&&
		!rtc.pending&&rtc.enabled&&events.count==0,
		"a clock change clears a stale pending latch");
	rtc.pending=true;
	check(alarmd_service_cancel(&service,service.alarms[0].id)==0&&
		service.count==1&&!rtc.pending&&rtc.enabled&&
		rtc.unix_sec==second.unix_sec&&events.count==0,
		"cancel and rearm clear a stale pending latch");
	alarmd_alarm earlier={.unix_sec=time(NULL)+30,.name="pending-earlier"};
	rtc.pending=true;
	check(alarmd_service_set(&service,&earlier)==0&&service.count==2&&
		!rtc.pending&&rtc.enabled&&rtc.unix_sec==earlier.unix_sec&&events.count==0,
		"a new earlier alarm clears a stale pending latch");
out:
	fake_read_error=0;
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_startup_pipe(void){
	fake_rtc rtc={0};
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_STARTUP_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int ready[2],saved_fd;
	char text[4]={0};
	if(pipe(ready)<0){printf("FAIL: service readiness pipe opens\n");failed++;return;}
	saved_fd=dup(ready[1]);
	close(ready[1]);
	char fd_text[32];
	snprintf(fd_text,sizeof(fd_text),"%d",saved_fd);
	setenv("ESYSMGR_STARTUP_FD",fd_text,1);
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,"service starts with readiness pipe");
	check(read(ready[0],text,3)==3&&!memcmp(text,"OK\n",3),"service reports readiness");
	close(ready[0]);
	close(saved_fd);
	unsetenv("ESYSMGR_STARTUP_FD");
	check(alarmd_service_destroy(&service)==0,"service closes after readiness");
}

static int rtc_provider(int ready_fd){
	fake_rtc rtc={0};
	int bus=ipcbus_create();
	ipcbus_value*instance=ipcbus_value_int(1);
	if(bus<0)return 1;
	if(!instance)return 2;
	rtc.instance_prop=ipcbus_create_property(bus,TEST_RTC_PATH,"Instance",IPCBUS_PROP_READONLY,instance,NULL,NULL);
	ipcbus_value_free(instance);
	if(rtc.instance_prop<0)return 2;
	ipcbus_value*timev=ipcbus_value_map();
	if(!timev)return 2;
	ipcbus_value_set(timev,"valid",ipcbus_value_bool(true));
	ipcbus_value_set(timev,"unix_sec",ipcbus_value_int(time(NULL)));
	ipcbus_value_set(timev,"nsec",ipcbus_value_int(0));
	rtc.time_prop=ipcbus_create_property(
		bus,TEST_RTC_PATH,"Time",IPCBUS_PROP_READONLY,timev,NULL,NULL);
	ipcbus_value_free(timev);
	if(rtc.time_prop<0)return 2;
	rtc.alarm_prop=ipcbus_create_property(
		bus,TEST_RTC_PATH,"Alarm",IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(rtc.alarm_prop<0)return 2;
	rtc.alarm_events=ipcbus_create_channel(bus,TEST_RTC_PATH,"AlarmEvents");
	if(rtc.alarm_events<0)return 2;
	if(ipcbus_chmod(rtc.alarm_events,0400)<0)return 2;
	rtc.changed_events=ipcbus_create_channel(bus,TEST_RTC_PATH,"Changed");
	if(rtc.changed_events<0||ipcbus_chmod(rtc.changed_events,0444)<0)return 2;
	ipcbus_value*caps=ipcbus_value_map();
	if(!caps)return 2;
	ipcbus_value_set(caps,"set_alarm",ipcbus_value_bool(true));
	ipcbus_value_set(caps,"granularity_sec",ipcbus_value_int(1));
	ipcbus_value_set(caps,"range_min_sec",ipcbus_value_int(0));
	ipcbus_value_set(caps,"range_max_sec",ipcbus_value_int((int64_t)UINT32_MAX));
	ipcbus_value_set(caps,"horizon_sec",ipcbus_value_int(0));
	rtc.caps_prop=ipcbus_create_property(
		bus,TEST_RTC_PATH,"Capabilities",IPCBUS_PROP_READONLY,caps,NULL,NULL);
	ipcbus_value_free(caps);
	if(rtc.caps_prop<0)return 2;
	int set_alarm=ipcbus_create_method(bus,TEST_RTC_PATH,"SetAlarm",rtc_set_alarm,&rtc);
	if(set_alarm<0||ipcbus_chmod(set_alarm,0600)<0)return 2;
	ipcbus_writer initial;
	ipcbus_writer_init(&initial,NULL,0);
	ipcbus_write_map_begin(&initial);
	ipcbus_write_key(&initial,"enabled");ipcbus_write_bool(&initial,false);
	ipcbus_write_key(&initial,"pending");ipcbus_write_bool(&initial,false);
	ipcbus_write_key(&initial,"unix_sec");ipcbus_write_int(&initial,0);
	ipcbus_write_map_end(&initial);
	(void)ipcbus_property_set_writer(rtc.alarm_prop,&initial);
	ipcbus_writer_fini(&initial);
	char byte=0;
	if(write(ready_fd,&byte,1)!=1)return 5;
	for(unsigned i=0;i<1000&&!rtc.enabled;i++)if(ipcbus_poll(bus,10)<0)return 3;
	ipcbus_writer timew;
	ipcbus_writer_init(&timew,NULL,0);
	ipcbus_write_map_begin(&timew);
	ipcbus_write_key(&timew,"valid");ipcbus_write_bool(&timew,true);
	ipcbus_write_key(&timew,"unix_sec");ipcbus_write_int(&timew,rtc.unix_sec);
	ipcbus_write_key(&timew,"nsec");ipcbus_write_int(&timew,0);
	ipcbus_write_map_end(&timew);
	(void)ipcbus_property_set_writer(rtc.time_prop,&timew);
	ipcbus_writer_fini(&timew);
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"pending");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,rtc.unix_sec);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_property_set_writer(rtc.alarm_prop,&writer);
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"field");ipcbus_write_string(&writer,"alarm");
	ipcbus_write_map_end(&writer);
	(void)ipcbus_send_channel_writer(rtc.alarm_events,&writer);
	ipcbus_writer_fini(&writer);
	for(unsigned i=0;i<10;i++)if(ipcbus_poll(bus,10)<0)return 3;
	rtc.enabled=false;
	return 0;
}

static void delayed_write_alarm(fake_rtc*rtc){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");ipcbus_write_bool(&writer,rtc->enabled);
	ipcbus_write_key(&writer,"pending");ipcbus_write_bool(&writer,rtc->pending);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,rtc->unix_sec);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_property_set_writer(rtc->alarm_prop,&writer);
	ipcbus_writer_fini(&writer);
}

static void delayed_write_time(fake_rtc*rtc,int64_t offset){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"valid");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"unix_sec");
	ipcbus_write_int(&writer,(int64_t)time(NULL)+offset);
	ipcbus_write_key(&writer,"nsec");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_property_set_writer(rtc->time_prop,&writer);
	ipcbus_writer_fini(&writer);
}

static void delayed_send_changed(fake_rtc*rtc,const char*field){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"field");ipcbus_write_string(&writer,field);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_send_channel_writer(rtc->changed_events,&writer);
	ipcbus_writer_fini(&writer);
}

static void delayed_alarm_event(fake_rtc*rtc,bool hardware){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"field");ipcbus_write_string(&writer,"alarm");
	if(hardware){
		ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,2);
		ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,rtc->unix_sec);
		ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,rtc->generation);
	}
	ipcbus_write_map_end(&writer);
	(void)ipcbus_send_channel_writer(rtc->alarm_events,&writer);
	ipcbus_writer_fini(&writer);
}

static int delayed_set_alarm(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	int64_t enabled,sec=0,generation=0;
	bool have_time;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"enabled"),&enabled)||
		(enabled!=0&&enabled!=1))return -EINVAL;
	have_time=ipcbus_view_get(message->value,"unix_sec").at!=NULL;
	if(have_time&&!ipcbus_view_int(ipcbus_view_get(message->value,"unix_sec"),&sec))
		return -EINVAL;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"generation"),&generation);
	rtc->enabled=enabled!=0;
	if(rtc->enabled&&have_time)rtc->unix_sec=sec;
	if(generation>0)rtc->generation=(uint64_t)generation;
	else if(rtc->enabled&&!rtc->generation)rtc->generation=1;
	rtc->pending=false;
	delayed_write_alarm(rtc);
	delayed_alarm_event(rtc,false);
	if(rtc->enabled&&!rtc->hardware_sent&&rtc->auto_hardware){
		rtc->hardware_sent=true;
		rtc->pending=true;
		delayed_write_alarm(rtc);
		delayed_alarm_event(rtc,true);
	}
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,(int64_t)rtc->generation);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int delayed_set_time_call(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	int64_t offset;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"offset"),&offset))
		return -EINVAL;
	delayed_write_time(rtc,offset);
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	int r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int delayed_set_auto_call(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	int64_t enabled;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"enabled"),&enabled))
		return -EINVAL;
	rtc->auto_hardware=enabled!=0;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	int r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int delayed_emit_event_call(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	ipcbus_view value=message->value;
	int64_t sec,generation;
	(void)bus;
	if(!ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),&sec)||
		!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation))
		return -EINVAL;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"field");ipcbus_write_string(&writer,"alarm");
	ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,3);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,sec);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,generation);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_send_channel_writer(rtc->alarm_events,&writer)<0?(errno?:EIO):0;
	ipcbus_writer_fini(&writer);
	if(r)return -r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int delayed_flood_changed_call(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	(void)bus,(void)message;
	for(unsigned index=0;index<256;index++)delayed_send_changed(rtc,"alarm");
	delayed_send_changed(rtc,"time");
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	int r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static int delayed_flood_alarm_call(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	fake_rtc*rtc=userdata;
	(void)bus,(void)message;
	for(unsigned index=0;index<300;index++){
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"field");ipcbus_write_string(&writer,"alarm");
		ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,0);
		ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,0);
		ipcbus_write_map_end(&writer);
		(void)ipcbus_send_channel_writer(rtc->alarm_events,&writer);
		ipcbus_writer_fini(&writer);
	}
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	int r=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return r;
}

static bool delayed_provider_auto=true;
static uint32_t delayed_provider_granularity=1;
static int64_t delayed_provider_range_max=(int64_t)UINT32_MAX;
static uint32_t delayed_provider_horizon;

static int rtc_delayed_provider(int ready_fd){
	fake_rtc rtc={.auto_hardware=delayed_provider_auto};
	int bus=ipcbus_create();
	if(bus<0)return 1;
	ipcbus_value*instance=ipcbus_value_int(1);
	if(!instance)return 2;
	rtc.instance_prop=ipcbus_create_property(
		bus,TEST_RTC_DELAYED_PATH,"Instance",IPCBUS_PROP_READONLY,instance,NULL,NULL);
	ipcbus_value_free(instance);
	if(rtc.instance_prop<0)return 2;
	ipcbus_value*timev=ipcbus_value_map();
	if(!timev)return 2;
	ipcbus_value_set(timev,"valid",ipcbus_value_bool(true));
	ipcbus_value_set(timev,"unix_sec",ipcbus_value_int(time(NULL)));
	ipcbus_value_set(timev,"nsec",ipcbus_value_int(0));
	rtc.time_prop=ipcbus_create_property(
		bus,TEST_RTC_DELAYED_PATH,"Time",IPCBUS_PROP_READONLY,timev,NULL,NULL);
	ipcbus_value_free(timev);
	if(rtc.time_prop<0)return 2;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"pending");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"unix_sec");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	rtc.alarm_prop=ipcbus_create_property_writer(
		bus,TEST_RTC_DELAYED_PATH,"Alarm",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	if(rtc.alarm_prop<0)return 2;
	rtc.alarm_events=ipcbus_create_channel(
		bus,TEST_RTC_DELAYED_PATH,"AlarmEvents");
	if(rtc.alarm_events<0||ipcbus_chmod(rtc.alarm_events,0400)<0)return 2;
	rtc.changed_events=ipcbus_create_channel(
		bus,TEST_RTC_DELAYED_PATH,"Changed");
	if(rtc.changed_events<0||ipcbus_chmod(rtc.changed_events,0444)<0)return 2;
	ipcbus_value*caps=ipcbus_value_map();
	if(!caps)return 2;
	ipcbus_value_set(caps,"set_alarm",ipcbus_value_bool(true));
	ipcbus_value_set(caps,"granularity_sec",
		ipcbus_value_int(delayed_provider_granularity));
	ipcbus_value_set(caps,"range_min_sec",ipcbus_value_int(0));
	ipcbus_value_set(caps,"range_max_sec",
		ipcbus_value_int(delayed_provider_range_max));
	ipcbus_value_set(caps,"horizon_sec",
		ipcbus_value_int(delayed_provider_horizon));
	rtc.caps_prop=ipcbus_create_property(
		bus,TEST_RTC_DELAYED_PATH,"Capabilities",IPCBUS_PROP_READONLY,caps,NULL,NULL);
	ipcbus_value_free(caps);
	if(rtc.caps_prop<0)return 2;
	int set_alarm=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"SetAlarm",delayed_set_alarm,&rtc);
	if(set_alarm<0||ipcbus_chmod(set_alarm,0600)<0)return 2;
	int set_time=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"SetFakeTime",delayed_set_time_call,&rtc);
	if(set_time<0||ipcbus_chmod(set_time,0600)<0)return 2;
	int set_auto=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"SetAutoEvent",delayed_set_auto_call,&rtc);
	if(set_auto<0||ipcbus_chmod(set_auto,0600)<0)return 2;
	int emit=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"EmitAlarmEvent",delayed_emit_event_call,&rtc);
	if(emit<0||ipcbus_chmod(emit,0600)<0)return 2;
	int flood=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"FloodChanged",delayed_flood_changed_call,&rtc);
	if(flood<0||ipcbus_chmod(flood,0600)<0)return 2;
	int flood_alarm=ipcbus_create_method(
		bus,TEST_RTC_DELAYED_PATH,"FloodAlarm",delayed_flood_alarm_call,&rtc);
	if(flood_alarm<0||ipcbus_chmod(flood_alarm,0600)<0)return 2;
	char byte=0;
	if(write(ready_fd,&byte,1)!=1)return 5;
	for(;;)if(ipcbus_poll(bus,100)<0)break;
	return 0;
}

static void test_delayed_alarm_event(void){
	int ready[2];
	char byte=0;
	struct timespec original={0};
	bool wall_stepped=false;
	if(pipe(ready)<0){printf("FAIL: delayed RTC provider pipe\n");failed++;return;}
	pid_t child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	if(!check(child>0&&read(ready[0],&byte,1)==1,
		"delayed RTC provider publishes its objects")){
		if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		close(ready[0]);
		return;
	}
	close(ready[0]);
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_DELAYED_SERVICE_PATH};
	test_events events={0};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"delayed alarm service opens"))goto close;
	if(client>=0)watch=alarmd_client_watch(client,config.path,test_event,&events);
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetAutoEvent",
		"enabled",0,NULL,0),"disable the automatic delayed hardware event");
	alarmd_alarm alarm={.unix_sec=time(NULL)+120,.name="delayed"};
	if(!check(!alarmd_service_set(&service,&alarm)&&service.count==1&&service.rtc_armed,
		"delayed alarm is armed before the hardware event is dispatched"))goto close;
	uint64_t id=service.alarms[0].id;
	check(alarmd_service_clock_changed(&service)==0,
		"a clock change rearms before the delayed hardware event");
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetFakeTime",
		"offset",service.rtc_hw_deadline-(int64_t)time(NULL)+1,NULL,0),
		"move the delayed RTC past the armed deadline");
	wall_stepped=fake_wall_reach(alarm.unix_sec+1,&original);
	check(wall_stepped,"advance realtime with the delayed RTC event");
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"EmitAlarmEvent",
		"unix_sec",service.rtc_hw_deadline,"generation",
		(int64_t)service.rtc_generation),
		"queue the delayed hardware event for the current arming");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0&&
		ipcbus_poll(client,0)>=0,
		"the delayed hardware event is dispatched");
	bool enabled=false,pending=false;
	int64_t deadline=0;
	check(service.count==0&&events.count==1&&events.id==id&&
		!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		!enabled&&!pending,
		"the delayed hardware event fires the alarm once and disarms it");
close:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	kill(child,SIGKILL);
	waitpid(child,NULL,0);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static void test_stale_alarm_generation(void){
	int ready[2];
	char byte=0;
	if(pipe(ready)<0){printf("FAIL: stale generation provider pipe\n");failed++;return;}
	pid_t child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	if(!check(child>0&&read(ready[0],&byte,1)==1,
		"stale generation provider starts")){
		if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		close(ready[0]);
		return;
	}
	close(ready[0]);
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_STALE_SERVICE_PATH};
	test_events events={0};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"stale generation service opens"))goto close;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetAutoEvent",
		"enabled",0,NULL,0),"disable the automatic test event");
	alarmd_alarm alarm={.unix_sec=time(NULL)+120,.name="generation"};
	if(!check(!alarmd_service_set(&service,&alarm)&&service.count==1,
		"stale generation alarm is armed"))goto close;
	bool enabled=false,pending=false;
	int64_t hardware=0;
	check(!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&hardware),
		"stale generation test reads the hardware deadline");
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"EmitAlarmEvent",
		"unix_sec",hardware,"generation",0),
		"stale generation event is queued");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0&&
		ipcbus_poll(client,0)>=0,
		"stale generation event is dispatched");
	check(service.count==1&&events.count==0&&service.rtc_armed&&
		!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&hardware)&&
		enabled&&!pending,
		"a stale alarm generation cannot fire the rearmed alarm");
close:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	kill(child,SIGKILL);
	waitpid(child,NULL,0);
}

static void test_same_alarm_rearm_generation(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+120,.name="same-rearm"};
	if(!check(!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&alarm),
		"same-alarm rearm service arms"))goto out;
	uint64_t old_generation=service.rtc_generation;
	int64_t old_hardware=service.rtc_hw_deadline;
	rtc.time_offset=-30;
	if(!check(!alarmd_service_clock_changed(&service)&&service.count==1,
		"a backward RTC step rearms the same alarm"))goto out;
	check(service.rtc_generation&&service.rtc_generation!=old_generation,
		"a same-alarm hardware rearm uses a fresh generation");
	check(service.rtc_hw_deadline!=old_hardware,
		"a same-alarm rearm records its new hardware deadline");
	check(!alarmd_service_alarm_event(&service,old_hardware,old_generation)&&
		service.count==1&&service.rtc_armed,
		"a delayed old IRQ cannot fire the rearmed same alarm");
out:
	fake_read_error=0;
	alarmd_service_destroy(&service);
}

static void test_changed_lost_refresh(void){
	int ready[2];
	char byte=0;
	if(pipe(ready)<0){printf("FAIL: changed lost provider pipe\n");failed++;return;}
	pid_t child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	if(!check(child>0&&read(ready[0],&byte,1)==1,
		"changed lost provider starts")){
		if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		close(ready[0]);
		return;
	}
	close(ready[0]);
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_LOST_SERVICE_PATH};
	test_events events={0};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"changed lost service opens"))goto close;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetAutoEvent",
		"enabled",0,NULL,0),"disable the changed-lost automatic event");
	alarmd_alarm alarm={.unix_sec=time(NULL)+300,.name="lost"};
	if(!check(!alarmd_service_set(&service,&alarm)&&service.count==1,
		"changed lost alarm is armed"))goto close;
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetFakeTime",
		"offset",-30,NULL,0),"move the fake RTC one domain");
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"FloodChanged",
		NULL,0,NULL,0),"overflow the Changed subscription");
	for(unsigned index=0;index<20;index++)
		(void)alarmd_backend_rtc_poll(service.backend_opaque);
	bool enabled=false,pending=false;
	int64_t hardware=0;
	check(service.rtc_offset<-20&&service.rtc_armed&&service.count==1&&
		!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&hardware)&&
		enabled&&!pending&&hardware==service.rtc_hw_deadline&&
		hardware==service.rtc_deadline+service.rtc_offset,
		"a lost Changed notification refreshes the RTC offset");
	check(events.count==0,"a lost Changed notification does not fire an alarm");
close:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	kill(child,SIGKILL);
	waitpid(child,NULL,0);
}

static void test_alarm_lost_resync(void){
	int ready[2];
	char byte=0;
	pid_t child=-1;
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_ALARM_LOST_SERVICE_PATH};
	int client=ipcbus_create();
	if(pipe(ready)<0){printf("FAIL: alarm lost provider pipe\n");failed++;return;}
	child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	if(!check(child>0&&read(ready[0],&byte,1)==1,
		"alarm lost RTC provider starts"))goto out;
	close(ready[0]);
	ready[0]=ready[1]=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"alarm lost service opens"))goto out;
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetAutoEvent",
		"enabled",0,NULL,0),"disable automatic alarm event for loss test");
	alarmd_alarm alarm={.unix_sec=time(NULL)+300,.name="lost-alarm"};
	if(!check(!alarmd_service_set(&service,&alarm)&&service.count==1&&service.rtc_armed,
		"alarm lost baseline is armed"))goto out;
	check(!test_method_call(client,TEST_RTC_DELAYED_PATH,"FloodAlarm",
		NULL,0,NULL,0),"flood the AlarmEvents subscription");
	for(unsigned index=0;index<20;index++)
		(void)alarmd_backend_rtc_poll(service.backend_opaque);
	int step_r=alarmd_service_step(&service,0);
	check(step_r>=0&&service.running&&!service.pending_error&&service.count==1&&
		service.rtc_armed,
		"IPCBUS_MSG_LOST resyncs the RTC alarm without ending the daemon");
out:
	if(ready[0]>=0)close(ready[0]);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
}

static void test_rtc_backend_recover(void){
	bool previous_auto=delayed_provider_auto;
	uint32_t previous_granularity=delayed_provider_granularity;
	int64_t previous_range_max=delayed_provider_range_max;
	uint32_t previous_horizon=delayed_provider_horizon;
	int ready[2];
	char byte=0;
	pid_t first=-1,second=-1;
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_RECOVER_SERVICE_PATH};
	uint64_t old_generation=0;
	int client=ipcbus_create();
	delayed_provider_auto=false;
	if(pipe(ready)<0){printf("FAIL: RTC recovery provider pipe\n");failed++;return;}
	first=fork();
	if(first==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	ready[1]=-1;
	if(!check(first>0&&read(ready[0],&byte,1)==1,
		"RTC recovery first provider starts"))goto out;
	close(ready[0]);
	ready[0]=-1;
	if(!check(!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"RTC recovery service opens"))goto out;
	alarmd_alarm alarm={.unix_sec=time(NULL)+300,.name="recover"};
	if(!check(!alarmd_service_set(&service,&alarm)&&service.rtc_armed,
		"RTC recovery alarm is armed"))goto out;
	old_generation=service.rtc_generation;
	kill(first,SIGKILL);
	waitpid(first,NULL,0);
	first=-1;
	for(unsigned index=0;index<50&&!service.retry_ms;index++)
		(void)alarmd_service_step(&service,10);
	check(service.running&&service.count==1&&!service.pending_error,
		"an RTC provider hangup keeps the daemon alive");
	if(pipe(ready)<0){printf("FAIL: RTC recovery second pipe\n");failed++;goto out;}
	delayed_provider_granularity=30;
	delayed_provider_range_max=2000000000LL;
	delayed_provider_horizon=3600;
	second=fork();
	if(second==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	ready[1]=-1;
	if(!check(second>0&&read(ready[0],&byte,1)==1,
		"RTC recovery second provider starts"))goto out;
	close(ready[0]);
	ready[0]=-1;
	for(unsigned index=0;index<300&&
		!(service.rtc_armed&&!service.rtc_need_recover&&
		service.rtc_generation!=old_generation);index++)
		(void)alarmd_service_step(&service,10);
	check(service.running&&service.count==1&&service.rtc_armed&&
		!service.rtc_need_recover&&service.rtc_generation!=old_generation&&
		!service.pending_error,
		"RTC provider recovery rebuilds the backend and reprograms the alarm");
	if(client>=0){
		ipcbus_result caps={0};
		int64_t number;
		bool caps_ok=!ipcbus_read_property(client,config.path,"Capabilities",&caps)&&
			ipcbus_view_int(ipcbus_view_get(caps.value,"granularity_sec"),&number)&&
			number==30&&
			ipcbus_view_int(ipcbus_view_get(caps.value,"range_max_sec"),&number)&&
			number==2000000000LL&&
			ipcbus_view_int(ipcbus_view_get(caps.value,"horizon_sec"),&number)&&
			number==3600;
		ipcbus_result_release(client,&caps);
		check(caps_ok,"RTC recovery refreshes alarmd Capabilities");
	}else check(false,"RTC recovery capabilities client opens");
out:
	if(ready[0]>=0)close(ready[0]);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	if(first>0){kill(first,SIGKILL);waitpid(first,NULL,0);}
	if(second>0){kill(second,SIGKILL);waitpid(second,NULL,0);}
	delayed_provider_auto=previous_auto;
	delayed_provider_granularity=previous_granularity;
	delayed_provider_range_max=previous_range_max;
	delayed_provider_horizon=previous_horizon;
}

static int64_t test_monotonic_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

static int capture_stderr_start(int*read_fd){
	int fds[2],saved;
	if(pipe(fds)<0)return -1;
	saved=dup(STDERR_FILENO);
	if(saved<0){close(fds[0]);close(fds[1]);return -1;}
	fflush(stderr);
	if(dup2(fds[1],STDERR_FILENO)<0){
		close(saved);close(fds[0]);close(fds[1]);
		return -1;
	}
	close(fds[1]);
	*read_fd=fds[0];
	return saved;
}

static size_t capture_stderr_stop(int saved,int read_fd,char*out,size_t size){
	ssize_t bytes;
	fflush(stderr);
	(void)dup2(saved,STDERR_FILENO);
	close(saved);
	bytes=read(read_fd,out,size-1);
	close(read_fd);
	if(bytes<0)bytes=0;
	out[bytes]=0;
	return (size_t)bytes;
}

static void test_read_error_software_delivery(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="read-error-software"};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&alarm),
		"software path service stages an alarm"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"software path client watches Events"))goto out;
	service.alarms[0].unix_sec=time(NULL)-1;
	fake_read_error=EIO;
	(void)alarmd_service_tick(&service);
	(void)ipcbus_poll(client,0);
	check(service.count==0&&events.count==1,
		"an overdue alarm is delivered through the software path when read_alarm fails");
out:
	fake_read_error=0;
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_retry_no_busy_poll(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="retry-poll"};
	int64_t start,end;
	int calls;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm),"retry poll service arms"))goto out;
	service.alarms[0].unix_sec=time(NULL)-1;
	fake_read_error=EIO;
	start=test_monotonic_ms();
	service.retry_ms=(uint64_t)start+400;
	calls=fake_set_calls;
	(void)alarmd_service_step(&service,-1);
	end=test_monotonic_ms();
	check(end-start<250&&service.count==0&&fake_set_calls==calls,
		"retry backoff still delivers an overdue alarm without rewriting hardware");
out:
	fake_read_error=0;
	alarmd_service_destroy(&service);
}

static void test_retry_backoff_and_log(void){
	static const uint32_t expected[]={
		100,200,400,800,1600,3200,6400,12800,25600,30000,30000
	};
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	char log[2048];
	size_t length,count=0;
	int read_fd=-1,saved=-1;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"backoff service opens"))return;
	saved=capture_stderr_start(&read_fd);
	if(!check(saved>=0&&read_fd>=0,"capture retry log"))goto out;
	for(size_t i=0;i<sizeof(expected)/sizeof(expected[0]);i++){
		int64_t after,delay;
		service.retry_ms=1;
		alarmd_service_note_transient(&service,EIO);
		after=test_monotonic_ms();
		delay=(int64_t)service.retry_ms-after;
		check(delay>=(int64_t)expected[i]-50&&delay<=(int64_t)expected[i]+100,
			i==0?"first retry uses the minimum backoff":
			i+1==sizeof(expected)/sizeof(expected[0])?
			"retry backoff is capped at 30 seconds":
			"retry backoff grows exponentially");
	}
	length=capture_stderr_stop(saved,read_fd,log,sizeof(log));
	saved=read_fd=-1;
	for(char*cursor=log;(cursor=strstr(cursor,"transient failure"));cursor++)count++;
	check(count==1&&length>0,"repeated transient errors are logged once");
out:
	if(saved>=0){dup2(saved,STDERR_FILENO);close(saved);}
	if(read_fd>=0)close(read_fd);
	alarmd_service_destroy(&service);
}

static void test_enable_failure_retries(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm existing={.unix_sec=time(NULL)+60,.name="enable-retry"};
	alarmd_alarm replacement={.unix_sec=time(NULL)+120,.name="enable-retry-2"};
	uint64_t existing_id;
	uint64_t start;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"enable retry service opens"))goto out;
	check(!alarmd_service_set(&service,&existing)&&service.count==1&&rtc.enabled,
		"enable retry service arms an existing alarm");
	existing_id=service.alarms[0].id;
	rtc.enable_error=EIO;
	check(alarmd_service_set(&service,&replacement)==EIO&&service.count==1&&
		service.alarms[0].id==existing_id&&!rtc.enabled&&
		!service.rtc_permanent&&service.retry_ms&&service.retry_delay_ms==100,
		"one failed Set keeps the existing alarm and starts one transient retry backoff");
	start=(uint64_t)test_monotonic_ms();
	check(service.retry_ms<=start&&!service.rtc_armed,
		"the RTC a failed Set left off is repaired at once");
	check(alarmd_service_step(&service,0)==0&&!rtc.enabled&&
		service.retry_delay_ms>=200&&service.retry_ms>=start+200,
		"a repair that fails backs off");
	for(unsigned index=0;index<5;index++){
		service.retry_ms=1;
		check(alarmd_service_tick(&service)==EIO&&service.count==1&&
			!service.rtc_permanent,
			"persistent enable failures never demote the RTC permanently");
	}
	rtc.enable_error=0;
	check(!alarmd_service_clock_changed(&service)&&service.rtc_armed&&rtc.enabled&&
		!service.retry_ms,"a time change clears the retry cap and repairs the RTC");
out:
	alarmd_service_destroy(&service);
}

static void test_permanent_error_fallback(void){
	fake_rtc rtc={.enable_error=EOPNOTSUPP};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="permanent"};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service),
		"permanent fallback service opens"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"permanent fallback client watches Events"))goto out;
	check(!alarmd_service_set(&service,&alarm)&&service.count==1&&
		!service.rtc_armed&&service.rtc_software_deadline==alarm.unix_sec&&
		!rtc.enabled&&!service.retry_ms,
		"a permanent RTC error falls back to the software timer");
	service.alarms[0].unix_sec=time(NULL)-1;
	check(!alarmd_service_tick(&service)&&service.count==0,
		"the software fallback still delivers the alarm");
	(void)ipcbus_poll(client,0);
	check(events.count==1,"the software fallback emits one event");
	alarmd_service_destroy(&service);
	rtc.enable_error=0;
	alarm.unix_sec=time(NULL)+60;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm),
		"permanent read fallback service stages an alarm"))goto out;
	fake_read_error=EOPNOTSUPP;
	service.alarms[0].unix_sec=time(NULL)-1;
	check(!alarmd_service_tick(&service)&&service.count==0,
		"a permanent read_alarm error still delivers via software");
	fake_read_error=0;
out:
	fake_read_error=0;
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_request_error_does_not_demote_rtc(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="request-error"};
	reset_fake_backend();
	fake_set_error=EINVAL;
	fake_set_error_call=2;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"request error service opens"))goto out;
	check(!alarmd_service_set(&service,&alarm)&&service.count==1&&
		service.rtc_armed&&!service.rtc_permanent,
		"a one-request EINVAL retries without demoting the RTC");
out:
	fake_set_error=0;
	fake_set_error_call=0;
	alarmd_service_destroy(&service);
}

static void test_early_alarm_event_ignored(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	struct timespec original={0},tolerance_original={0};
	bool wall_stepped=false,tolerance_stepped=false;
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="early"};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&alarm),
		"early event service arms"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"early event client watches Events"))goto out;
	int64_t hardware=service.rtc_hw_deadline;
	tolerance_stepped=fake_wall_reach(alarm.unix_sec-1,&tolerance_original);
	check(tolerance_stepped,"advance realtime to the one-second tolerance");
	if(tolerance_stepped){
		fake_time_reach(&rtc,hardware-1);
		int tolerance_calls=fake_set_calls;
		check(!alarm_event_for_test(&service,hardware)&&service.count==1&&
			!service.rtc_need_reprogram&&fake_set_calls==tolerance_calls,
			"an alarm event within one second leaves hardware armed for poll");
		(void)clock_settime(CLOCK_REALTIME,&tolerance_original);
		tolerance_stepped=false;
	}
	fake_time_reach(&rtc,hardware-30);
	int calls=fake_set_calls;
	check(!alarm_event_for_test(&service,hardware)&&service.count==1&&
		!service.pending_error&&service.rtc_armed&&
		service.rtc_hw_deadline>hardware&&fake_set_calls>=calls+2,
		"an early RTC alarm event re-arms the final deadline");
	(void)ipcbus_poll(client,0);
	check(events.count==0,"the early RTC event does not deliver the alarm");
	wall_stepped=fake_wall_reach(alarm.unix_sec+1,&original);
	check(wall_stepped,"advance realtime to the final alarm deadline");
	fake_time_reach(&rtc,service.rtc_hw_deadline+1);
	check(!alarm_event_for_test(&service,service.rtc_hw_deadline)&&service.count==0,
		"the RTC alarm event delivers after the hardware deadline");
	(void)ipcbus_poll(client,0);
	check(events.count==1,"the due RTC event emits one alarm");
out:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
	if(tolerance_stepped)(void)clock_settime(CLOCK_REALTIME,&tolerance_original);
}

static void test_rtc_horizon_fallback(void){
	bool previous_auto=delayed_provider_auto;
	uint32_t previous_horizon=delayed_provider_horizon;
	struct timespec original={0},future={0};
	bool stepped=false;
	int ready[2];
	char byte=0;
	pid_t child;
	if(!check(!clock_gettime(CLOCK_REALTIME,&original),
		"horizon test samples realtime"))return;
	delayed_provider_auto=false;
	delayed_provider_horizon=24*60*60;
	if(pipe(ready)<0){
		printf("FAIL: horizon provider pipe\n");failed++;
		delayed_provider_auto=previous_auto;
		delayed_provider_horizon=previous_horizon;
		return;
	}
	child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_delayed_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	if(!check(child>0&&read(ready[0],&byte,1)==1,
		"horizon provider publishes its objects")){
		if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
		close(ready[0]);
		delayed_provider_auto=previous_auto;
		delayed_provider_horizon=previous_horizon;
		return;
	}
	close(ready[0]);
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_HORIZON_SERVICE_PATH};
	alarmd_alarm outside={.unix_sec=time(NULL)+2*(int64_t)delayed_provider_horizon,
		.name="outside-horizon"};
	alarmd_alarm inside={.name="inside-horizon"};
	int client=ipcbus_create();
	if(!check(!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,TEST_RTC_DELAYED_PATH),
		"horizon service opens"))goto close;
	check(!alarmd_service_set(&service,&outside)&&service.count==1&&
		service.rtc_armed&&service.rtc_deadline==outside.unix_sec&&
		service.rtc_horizon_wake_deadline==
			outside.unix_sec-(int64_t)delayed_provider_horizon&&
		service.rtc_hw_deadline==service.rtc_horizon_wake_deadline+
			service.rtc_offset,
		"an outside-horizon alarm arms a one-shot RTC wake at the boundary");
	int64_t wake_hardware=service.rtc_hw_deadline;
	uint64_t wake_generation=service.rtc_generation;
	future=original;
	future.tv_sec+=delayed_provider_horizon+2;
	stepped=!clock_settime(CLOCK_REALTIME,&future);
	check(stepped,"simulate resume after the horizon RTC wake");
	check(client>=0&&!test_method_call(client,TEST_RTC_DELAYED_PATH,"SetFakeTime",
		"offset",0,NULL,0)&&!test_method_call(client,TEST_RTC_DELAYED_PATH,
		"EmitAlarmEvent","unix_sec",wake_hardware,"generation",
		(int64_t)wake_generation)&&alarmd_backend_rtc_poll(service.backend_opaque)>=0&&
		service.count==1&&service.rtc_armed&&service.rtc_deadline==outside.unix_sec&&
		!service.rtc_horizon_wake_deadline&&
		service.rtc_hw_deadline==outside.unix_sec+service.rtc_offset,
		"the RTC wake after suspend re-arms the final in-horizon deadline");
	inside.unix_sec=time(NULL)+1800;
	check(!alarmd_service_set(&service,&inside)&&service.count==2&&
		service.rtc_armed,
		"a nearer alarm inside the RTC horizon is programmed");
	if(client>=0){
		ipcbus_result caps={0};
		int64_t horizon=0;
		bool ok=!ipcbus_read_property(client,config.path,"Capabilities",&caps)&&
			ipcbus_view_int(ipcbus_view_get(caps.value,"horizon_sec"),&horizon)&&
			horizon==(int64_t)delayed_provider_horizon;
		ipcbus_result_release(client,&caps);
		check(ok,"alarmd Capabilities reports the RTC horizon");
		ipcbus_destroy(client);
	}else check(false,"horizon capabilities client opens");
close:
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
	if(stepped)(void)clock_settime(CLOCK_REALTIME,&original);
	delayed_provider_auto=previous_auto;
	delayed_provider_horizon=previous_horizon;
}

static void test_rtc_horizon_iterative(void){
	static const int64_t horizon=3600;
	struct timespec original={0},future={0};
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_HORIZON_SERVICE_PATH,.backend=&fake_time_backend,
		.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.name="three-horizons"};
	bool stepped=false,initialized=false;
	if(!check(!clock_gettime(CLOCK_REALTIME,&original),
		"iterative horizon samples realtime"))return;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"iterative horizon service opens"))goto out;
	initialized=true;
	service.rtc_horizon_sec=(uint32_t)horizon;
	service.rtc_granularity_sec=60;
	service.rtc_range_min_sec=0;
	service.rtc_range_max_sec=UINT32_MAX;
	alarm.unix_sec=(int64_t)time(NULL)+3*horizon+30;
	if(alarm.unix_sec%60==0)alarm.unix_sec++;
	reset_fake_backend();
	if(!check(!alarmd_service_set(&service,&alarm),
		"alarm at least three horizons away is accepted"))goto out;
	check(service.rtc_armed&&service.rtc_deadline==alarm.unix_sec&&
		service.rtc_hw_deadline>(int64_t)time(NULL)&&
		service.rtc_hw_deadline-(int64_t)time(NULL)<=horizon&&
		service.rtc_hw_deadline%60==0&&
		service.rtc_horizon_wake_deadline==
			service.rtc_hw_deadline-service.rtc_offset,
		"a three-horizon deadline first arms an aligned RTC target within one horizon");
	int64_t first_hardware=service.rtc_hw_deadline;
	int first_calls=fake_set_calls;
	check(!alarm_event_for_test(&service,first_hardware)&&
		fake_set_calls>=first_calls+2&&service.rtc_armed&&
		service.rtc_hw_deadline-(int64_t)time(NULL)<=horizon,
		"an early RTC wake immediately re-arms inside the hardware horizon");
	future.tv_sec=service.rtc_horizon_wake_deadline+1;
	stepped=!clock_settime(CLOCK_REALTIME,&future);
	if(!check(stepped,"advance to the aligned intermediate RTC wake"))goto out;
	first_calls=fake_set_calls;
	check(!alarmd_service_tick(&service)&&
		fake_set_calls-first_calls<=2&&service.rtc_armed&&
		service.rtc_horizon_wake_deadline>(int64_t)time(NULL)&&
		service.rtc_hw_deadline-(int64_t)time(NULL)<=horizon,
		"a 60-second RTC granularity reprograms once at each horizon wake");
	first_calls=fake_set_calls;
	for(unsigned i=0;i<8;i++)(void)alarmd_service_tick(&service);
	check(fake_set_calls==first_calls,
		"a 60-second RTC granularity does not spin reprogramming at the boundary");
out:
	if(initialized)alarmd_service_destroy(&service);
	if(stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static void test_horizon_boundary_not_due(void){
	static const int64_t horizon=3600;
	fake_rtc rtc={.enable_offset_jump=horizon+120};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=(int64_t)time(NULL)+horizon+30,
		.name="horizon-boundary"};
	if(alarm.unix_sec%60==0)alarm.unix_sec++;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"horizon boundary service opens"))return;
	service.rtc_horizon_sec=(uint32_t)horizon;
	service.rtc_granularity_sec=60;
	service.rtc_range_min_sec=0;
	service.rtc_range_max_sec=UINT32_MAX;
	check(!alarmd_service_set(&service,&alarm)&&service.count==1&&
		service.rtc_due_deadline==alarm.unix_sec,
		"an intermediate RTC target crossed during programming requests a recheck");
	check(!alarmd_service_tick(&service)&&service.count==1&&
		(int64_t)time(NULL)<alarm.unix_sec&&service.rtc_armed&&
		service.rtc_hw_deadline-(int64_t)time(NULL)-rtc.time_offset<=horizon,
		"crossing an intermediate RTC target never delivers the final alarm early");
	alarmd_service_destroy(&service);
}

static void test_final_alarm_never_fires_early(void){
	struct timespec original={0},future={0};
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.name="final-deadline"};
	bool stepped=false,initialized=false;
	if(!check(!clock_gettime(CLOCK_REALTIME,&original),
		"final deadline samples realtime"))return;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"final deadline service opens"))goto out;
	initialized=true;
	service.rtc_granularity_sec=60;
	service.rtc_range_min_sec=0;
	service.rtc_range_max_sec=UINT32_MAX;
	alarm.unix_sec=(int64_t)time(NULL)+180;
	if(alarm.unix_sec%60==0)alarm.unix_sec++;
	check(!alarmd_service_set(&service,&alarm)&&service.rtc_armed,
		"final deadline is programmed in the RTC");
	int64_t hardware=service.rtc_hw_deadline;
	rtc.time_offset=3600;
	check(!alarm_event_for_test(&service,hardware)&&service.count==1,
		"an RTC that is ahead cannot deliver the final alarm before its wall deadline");
	rtc.time_offset=0;
	future.tv_sec=alarm.unix_sec+1;
	stepped=!clock_settime(CLOCK_REALTIME,&future);
	check(stepped&&!alarmd_service_tick(&service)&&service.count==0,
		"the final alarm fires after its wall deadline");
out:
	if(initialized)alarmd_service_destroy(&service);
	if(stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static __attribute__((noinline)) bool fill_tmpfs(const char*dir){
	char path[512];
	static char buffer[4096];
	int fd;
	if(snprintf(path,sizeof(path),"%s/fill",dir)>=(int)sizeof(path))return false;
	memset(buffer,'x',sizeof(buffer));
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)return false;
	for(;;){
		ssize_t written=write(fd,buffer,sizeof(buffer));
		if(written<0){int error=errno;close(fd);return error==ENOSPC;}
		if(!written){close(fd);return false;}
	}
}

static void test_enospc_delivery(void){
	const char*dir="/tmp/alarmd-selftest/full";
	const char*path="/tmp/alarmd-selftest/full/state";
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="enospc"};
	int client=ipcbus_create(),watch=-1,r=0;
	bool mounted=false,has_fill=false;
	char fill[512];
	snprintf(fill,sizeof(fill),"%s/fill",dir);
	if(!check(client>=0,"ENOSPC client opens"))goto out;
	if(!check(!mkdir(dir,0700)&&!mount("tmpfs",dir,"tmpfs",0,"size=64k"),
		"mount a small tmpfs for the ENOSPC test"))goto out;
	mounted=true;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm)&&service.count==1,
		"stage a persisted alarm before filling the volume"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"ENOSPC client watches Events"))goto out;
	if(!check(fill_tmpfs(dir),"fill the tmpfs until ENOSPC"))goto out;
	has_fill=true;
	service.alarms[0].unix_sec=time(NULL)-1;
	r=alarmd_service_tick(&service);
	(void)ipcbus_poll(client,0);
	check(!r&&service.count==1&&events.count==1&&
		!service.pending_error&&service.alarms[0].retry_ms,
		"ENOSPC during delivery keeps the daemon alive and the alarm queued");
	int64_t start=test_monotonic_ms();
	service.alarms[0].retry_ms=(uint64_t)start+400;
	for(unsigned i=0;i<8&&test_monotonic_ms()-start<200;i++)
		(void)alarmd_service_step(&service,-1);
	check(test_monotonic_ms()-start>=200&&service.count==1,
		"an undelivered overdue alarm waits for its backoff instead of spinning");
	service.alarms[0].retry_ms=1;
	r=alarmd_service_tick(&service);
	(void)ipcbus_poll(client,0);
	check(!r&&service.count==1&&events.count==1&&
		!service.pending_error&&service.alarms[0].retry_count>1,
		"a delivery retry on ENOSPC does not resend the event");
	check(!unlink(fill),"free space on the ENOSPC volume");
	has_fill=false;
	service.alarms[0].retry_ms=1;
	r=alarmd_service_tick(&service);
	(void)ipcbus_poll(client,0);
	check(!r&&service.count==0&&events.count==1,
		"the queued alarm commits once space is available without duplicate delivery");
out:
	if(has_fill)unlink(fill);
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	if(mounted)umount(dir);
	rmdir(dir);
}

static void test_delivery_backoff_bus_traffic(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	int64_t base=time(NULL)+60,start;
	alarmd_alarm first={.unix_sec=base,.name="backoff"},second={.unix_sec=base+1,.name="cancelled"};
	alarmd_alarm other={.unix_sec=base+2,.name="on-time"};
	int client=ipcbus_create(),watch=-1,channel;
	uint64_t failed_id,cancelled_id,retry;
	unsigned handled=0;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&first)&&
		!alarmd_service_set(&service,&second)&&service.count==2,
		"delivery backoff service stages two alarms"))goto out;
	failed_id=service.alarms[0].id,cancelled_id=service.alarms[1].id;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"delivery backoff client watches Events"))goto out;
	channel=service.events,service.events=-1;
	service.alarms[0].unix_sec=service.alarms[1].unix_sec=time(NULL)-1;
	check(!alarmd_service_tick(&service)&&service.count==2&&
		service.alarms[0].retry_count==1&&service.alarms[1].retry_count==1,
		"every due alarm is tried once before the backoff");
	service.events=channel;
	start=test_monotonic_ms();
	service.alarms[0].retry_ms=service.alarms[1].retry_ms=retry=(uint64_t)start+60000;
	for(unsigned i=0;i<4;i++){
		int call=alarmd_client_cancel_async(client,config.path,UINT64_C(1)<<40);
		if(call>=0&&alarmd_service_step(&service,1000)>0)handled++;
		(void)ipcbus_poll(client,0);
	}
	check(handled&&service.count==2&&!events.count&&service.alarms[0].retry_ms==retry,
		"bus events during the backoff do not repeat a failed delivery");
	check(!alarmd_service_cancel(&service,cancelled_id)&&service.count==1&&
		service.alarms[0].id==failed_id,"an alarm that waits for its backoff can be cancelled");
	if(!check(!alarmd_service_set(&service,&other)&&service.count==2&&
		service.alarms[0].retry_ms==retry&&!service.alarms[1].retry_count,
		"a new alarm leaves the delivery backoff alone"))goto out;
	service.alarms[1].unix_sec=time(NULL)+1;
	for(unsigned i=0;i<16&&service.count&&test_monotonic_ms()-start<30000;i++)
		(void)alarmd_service_step(&service,-1);
	for(unsigned i=0;i<4&&events.count<2;i++)(void)ipcbus_poll(client,0);
	check(!service.count&&test_monotonic_ms()-start<30000,
		"another alarm is delivered on time while a failed one waits");
	check(events.count==2&&events.id==failed_id,
		"a delivery that works repeats the failed one without its backoff");
out:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_delivery_backoff_rtc_wake(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	int64_t base=time(NULL)+60;
	alarmd_alarm first={.unix_sec=base,.name="undelivered"},second={.unix_sec=base+60,.name="wakes"};
	struct timespec original={0},ignored;
	bool wall_stepped=false;
	int client=ipcbus_create(),watch=-1,channel,calls;
	reset_fake_backend();
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&first)&&
		!alarmd_service_set(&service,&second)&&rtc.enabled&&rtc.unix_sec==base,
		"backoff wake service arms the first of two alarms"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"backoff wake client watches Events"))goto out;
	wall_stepped=fake_wall_reach(base,&original);
	if(!check(wall_stepped,"advance realtime to the alarm that is not delivered"))goto out;
	channel=service.events,service.events=-1;
	rtc.enabled=false,rtc.pending=true;
	check(!alarm_event_for_test(&service,base)&&service.count==2&&
		service.alarms[0].retry_count==1&&rtc.enabled&&
		rtc.unix_sec==service.alarms[0].retry_unix_sec&&
		rtc.unix_sec>base&&rtc.unix_sec<second.unix_sec,
		"a failed delivery programs the RTC for the end of its backoff");
	service.alarms[0].retry_ms=(uint64_t)test_monotonic_ms()+120000;
	service.alarms[0].retry_unix_sec=base+120;
	check(!alarmd_service_tick(&service)&&rtc.enabled&&rtc.unix_sec==second.unix_sec&&
		service.rtc_deadline==second.unix_sec,
		"the RTC wakes for the next alarm while a failed one still waits");
	calls=fake_set_calls;
	check(!alarmd_service_tick(&service)&&fake_set_calls==calls,
		"a tick in the backoff does not program the same wake again");
	if(!check(fake_wall_reach(second.unix_sec,&ignored),
		"advance realtime to the next alarm"))goto out;
	rtc.enabled=false,rtc.pending=true;
	check(!alarm_event_for_test(&service,second.unix_sec)&&service.count==2&&
		service.alarms[0].retry_count==1&&service.alarms[1].retry_count==1&&
		rtc.enabled&&rtc.unix_sec==service.alarms[1].retry_unix_sec&&rtc.unix_sec<base+120,
		"each failed alarm has its own backoff and the first to end is the next wake");
	service.events=channel;
	service.alarms[0].retry_ms=1;
	check(!alarmd_service_tick(&service)&&!service.count&&!rtc.enabled,
		"the repeated deliveries leave no wake behind");
	for(unsigned i=0;i<4&&events.count<2;i++)(void)ipcbus_poll(client,0);
	check(events.count==2,"both alarms are delivered after the backoff");
out:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static void test_delivery_backoff_limits(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int64_t later=time(NULL)+7200;
	alarmd_alarm failing={.unix_sec=later-3600,.name="failing"},other={.unix_sec=later,.name="other"};
	bool delays=true,wakes=true;
	int channel=-1;
	uint32_t delay=100;
	reset_fake_backend();
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&failing)&&!alarmd_service_set(&service,&other),
		"backoff limit service stages two alarms"))goto out;
	channel=service.events,service.events=-1;
	service.alarms[0].unix_sec=time(NULL)-1;
	for(unsigned failure=1;failure<=20;failure++){
		alarmd_alarm*alarm=&service.alarms[0];
		alarm->retry_ms=0;
		if(alarmd_service_tick(&service)||alarm->retry_count!=failure||
			alarm->retry_delay_ms!=delay)delays=false;
		if(!rtc.enabled||rtc.unix_sec!=(failure<=12?alarm->retry_unix_sec:later))wakes=false;
		delay=delay>=450000?900000:delay*2;
	}
	check(delays,"the backoff of a delivery doubles up to fifteen minutes");
	check(wakes,"only the first retries wake the system, and another alarm still does");
	check(!alarmd_service_cancel(&service,service.alarms[0].id)&&service.count==1&&
		rtc.enabled&&rtc.unix_sec==later,"cancelling the failed alarm keeps the other wake");
	if(!check(!alarmd_service_set(&service,&failing)&&service.count==2&&
		!service.alarms[0].retry_count,"an alarm that is set again starts afresh"))goto out;
	service.alarms[0].unix_sec=time(NULL)-1;
	check(!alarmd_service_tick(&service)&&service.alarms[0].retry_count==1&&
		service.alarms[0].retry_delay_ms==100&&rtc.enabled&&
		rtc.unix_sec==service.alarms[0].retry_unix_sec,
		"the first failure after that wakes the system again");
	service.alarms[0].retry_count=20;
	service.alarms[0].retry_delay_ms=900000;
	service.alarms[0].retry_ms=(uint64_t)test_monotonic_ms()+900000;
	service.alarms[1].unix_sec=time(NULL)-1;
	service.events=channel;
	check(!alarmd_service_tick(&service)&&!service.count&&!rtc.enabled,
		"a delivery that works ends the backoff of the others");
out:
	if(service.events<0)service.events=channel;
	alarmd_service_destroy(&service);
}

static void test_delivery_backoff_wall_step(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int64_t due=time(NULL)+60;
	alarmd_alarm alarm={.unix_sec=due,.name="stepped-back"};
	struct timespec original={0},ignored;
	bool wall_stepped=false;
	int channel=-1;
	reset_fake_backend();
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm),"wall step service stages an alarm"))goto out;
	channel=service.events,service.events=-1;
	wall_stepped=fake_wall_reach(due,&original);
	if(!check(wall_stepped&&!alarmd_service_tick(&service)&&service.alarms[0].retry_count==1,
		"the alarm fails once when it is due"))goto out;
	service.alarms[0].retry_ms=(uint64_t)test_monotonic_ms()+900000;
	service.alarms[0].retry_unix_sec=due+900;
	check(fake_wall_reach(due-30,&ignored)&&!alarmd_service_clock_changed(&service)&&
		service.count==1&&!service.alarms[0].retry_ms&&rtc.enabled&&rtc.unix_sec==due,
		"stepping the wall clock back wakes for the alarm itself");
	check(fake_wall_reach(due,&ignored)&&!alarmd_service_tick(&service)&&
		service.alarms[0].retry_count==2,
		"that wake is not lost to the old backoff, and continues its count");
out:
	if(service.events<0)service.events=channel;
	alarmd_service_destroy(&service);
	if(wall_stepped)(void)clock_settime(CLOCK_REALTIME,&original);
}

static void test_delivery_keeps_rtc_retry(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int64_t later=time(NULL)+7200;
	alarmd_alarm due={.unix_sec=later-3600,.name="due"},other={.unix_sec=later,.name="other"};
	uint64_t retry;
	reset_fake_backend();
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&due)&&!alarmd_service_set(&service,&other),
		"RTC retry service stages two alarms"))goto out;
	alarmd_service_note_transient(&service,EIO);
	service.retry_ms=retry=(uint64_t)test_monotonic_ms()+60000;
	rtc.enabled=false;
	service.alarms[0].unix_sec=time(NULL)-1;
	for(unsigned i=0;i<16&&service.count==2;i++)(void)alarmd_service_step(&service,0);
	check(service.count==1&&!rtc.enabled&&service.retry_ms==retry&&service.rtc_need_reprogram,
		"a delivery during the RTC backoff keeps the RTC retry");
	service.retry_ms=1;
	(void)alarmd_service_step(&service,0);
	check(!service.retry_ms&&rtc.enabled&&rtc.unix_sec==later,
		"the RTC retry then programs the next alarm");
out:
	alarmd_service_destroy(&service);
}

static void test_timerfd_only_wakeup(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+10,.name="timerfd-step"};
	struct timespec original={0},later={0};
	pid_t child=-1;
	int client=ipcbus_create(),watch=-1,r=-1,status=0;
	int64_t start,end;
	bool stepped=false;
	if(!check(client>=0&&!clock_gettime(CLOCK_REALTIME,&original)&&
		!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm),
		"timerfd wakeup service arms"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"timerfd wakeup client watches Events"))goto out;
	later=original;
	later.tv_sec+=10;
	start=test_monotonic_ms();
	child=fork();
	if(child==0){
		usleep(200000);
		_exit(clock_settime(CLOCK_REALTIME,&later)?1:0);
	}
	if(!check(child>0,"start the timerfd clock-step child"))goto out;
	r=alarmd_service_step(&service,-1);
	end=test_monotonic_ms();
	if(waitpid(child,&status,0)==child){
		stepped=WIFEXITED(status)&&WEXITSTATUS(status)==0;
		child=-1;
	}
	(void)ipcbus_poll(client,0);
	check(stepped&&r>=0&&service.count==0&&events.count==1&&
		end-start>=100&&end-start<2000,
		"a timerfd-only clock-step wakeup fires the alarm without an RTC event");
out:
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
	if(stepped)(void)clock_settime(CLOCK_REALTIME,&original);
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_deadline_wakeup_without_rtc_event(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+2,.name="timer-only"};
	int client=ipcbus_create(),watch=-1,r=0;
	int64_t start,end;
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&alarm),
		"timerfd wakeup service stages an alarm"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"timerfd wakeup client watches Events"))goto out;
	start=test_monotonic_ms();
	while(service.count){
		r=alarmd_service_step(&service,-1);
		if(r<0)break;
		if(test_monotonic_ms()-start>3000)break;
	}
	(void)ipcbus_poll(client,0);
	end=test_monotonic_ms();
	check(!r&&events.count==1&&service.count==0&&end-start>=900,
		"an alarm wakes and fires at its deadline without an RTC event");
out:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_rtc_process(void){
	int ready[2];
	char byte=0;
	if(pipe(ready)<0){printf("FAIL: RTC provider readiness pipe\n");failed++;return;}
	pid_t child=fork();
	if(child==0){
		close(ready[0]);
		int result=rtc_provider(ready[1]);
		close(ready[1]);
		_exit(result);
	}
	close(ready[1]);
	check(child>0,"RTC provider starts");
	ssize_t ready_bytes=read(ready[0],&byte,1);
	check(ready_bytes==1,"RTC provider publishes its objects");
	close(ready[0]);
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_RTC_PROCESS_PATH};
	int init_result=alarmd_service_init(&service,&config);
	if(init_result){failed++;alarmd_service_destroy(&service);return;}
	int open_rtc_result=alarmd_rtc_open(&service,TEST_RTC_PATH);
	check(open_rtc_result==0,"RTC provider is found");
	if(open_rtc_result){failed++;alarmd_service_destroy(&service);alarmd_rtc_close(&service);return;}
	check(service.rtc_granularity_sec==1&&service.rtc_range_min_sec==0&&
		service.rtc_range_max_sec==ALARMD_RTC_MAX_SEC,
		"alarmd reads RTC alarm granularity and range");
	int open_service_result=alarmd_service_open(&service);
	check(open_service_result==0,"service opens against RTC provider");
	if(open_service_result){failed++;alarmd_service_destroy(&service);alarmd_rtc_close(&service);return;}
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"rtc");
	int set_result=alarmd_service_set(&service,&alarm);
	check(set_result==0,"service sets the RTC alarm");
	if(set_result){failed++;alarmd_service_destroy(&service);alarmd_rtc_close(&service);return;}
	check(alarmd_service_open(&service)==EEXIST,"the bus path cannot be opened twice");
	int status=0;
	for(unsigned i=0;i<100&&(!WIFEXITED(status)||!WEXITSTATUS(status));i++){
		(void)alarmd_service_step(&service,10);
		if(waitpid(child,&status,WNOHANG)==child)break;
	}
	if(waitpid(child,&status,WNOHANG)!=child){kill(child,SIGKILL);waitpid(child,&status,0);}
	check(WIFEXITED(status)&&WEXITSTATUS(status)==0,"RTC provider sees the alarm");
	check(alarmd_service_destroy(&service)==0,"service closes after RTC test");
	alarmd_rtc_close(&service);
}

static void count_time_change(int bus,int subscription,const ipcbus_message*message,void*userdata){
	unsigned*count=userdata;
	const char*field=ipcbus_view_string(ipcbus_view_get(message->value,"field"),NULL);
	(void)bus,(void)subscription;
	if(message->type==IPCBUS_MSG_EVENT&&field&&!strcmp(field,"time"))(*count)++;
}

static bool read_rtc_seconds(int bus,const char*path,int64_t*seconds){
	ipcbus_result result={0};
	bool valid=false;
	bool ok=!ipcbus_read_property(bus,path,"Time",&result)&&
		ipcbus_view_bool(ipcbus_view_get(result.value,"valid"),&valid)&&valid&&
		ipcbus_view_int(ipcbus_view_get(result.value,"unix_sec"),seconds);
	ipcbus_result_release(bus,&result);
	return ok;
}

static bool rtc_follows_realtime(int bus,const char*path){
	time_t before=time(NULL);
	int64_t seconds;
	return before>=0&&read_rtc_seconds(bus,path,&seconds)&&
		seconds>=before-1&&seconds<=time(NULL)+1;
}

static int step_realtime(time_t seconds){
	struct timex adjust={.modes=ADJ_SETOFFSET,.time.tv_sec=seconds};
	return clock_adjtime(CLOCK_REALTIME,&adjust);
}

static bool near_seconds(int64_t left,int64_t right,int64_t tolerance){
	int64_t delta=left-right;
	if(delta<0)delta=-delta;
	return delta<=tolerance;
}

static int inject_rtc_set_time_error(
	int bus,const char*path,int64_t instance,int error
){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"instance");ipcbus_write_int(&writer,instance);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,error);
	ipcbus_write_map_end(&writer);
	if(writer.error)r=writer.error;
	else if(ipcbus_call_method_writer(bus,path,"TestSetTimeError",&writer,&result)<0)
		r=errno?:EIO;
	else if(result.status<0)r=-result.status;
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(bus,&result);
	return r;
}

static int test_method_call(
	int bus,const char*path,const char*name,
	const char*key1,int64_t value1,const char*key2,int64_t value2
){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	if(key1){ipcbus_write_key(&writer,key1);ipcbus_write_int(&writer,value1);}
	if(key2){ipcbus_write_key(&writer,key2);ipcbus_write_int(&writer,value2);}
	ipcbus_write_map_end(&writer);
	if(writer.error)r=writer.error;
	else if(ipcbus_call_method_writer(bus,path,name,&writer,&result)<0)
		r=errno?:EIO;
	else if(result.status<0)r=-result.status;
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(bus,&result);
	return r;
}

static void test_rtc_clock_step_failure(void){
	alarmd_service service;
	alarmd_service_config config={.path=TEST_RTC_STEP_FAIL_PATH};
	ipcbus_result page={0};
	bool enabled=false,pending=false;
	int64_t deadline=0,instance=0,rtc_before=0,rtc_after=0;
	int client=ipcbus_create(),r;
	struct timespec original;
	char rtc_path[256];
	if(!check(client>=0,"RTC failure test client opens"))return;
	ipcbus_set_timeout(client,1000);
	r=ipcbus_call_method(client,ALARMD_RTC_BUS_PATH,"ListPage",NULL,&page);
	ipcbus_view entries=ipcbus_view_get(page.value,"entries");
	const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL);
	bool found=!r&&!page.status&&path&&strlcpy(rtc_path,path,sizeof(rtc_path))<sizeof(rtc_path);
	ipcbus_result_release(client,&page);
	if(!check(found,"RTC failure test finds a provider"))goto close_client;
	if(!check(!ipcbus_read_property(client,rtc_path,"Instance",&page)&&
		ipcbus_view_int(page.value,&instance), "RTC failure test reads the instance"))goto close_client;
	ipcbus_result_release(client,&page);
	if(!check(!clock_gettime(CLOCK_REALTIME,&original),"RTC failure test samples realtime"))
		goto close_client;
	if(!check(!alarmd_service_init(&service,&config),"RTC failure test initializes alarmd"))
		goto close_client;
	if(!check(!alarmd_service_open_rtc(&service,rtc_path),"RTC failure test opens the real RTC"))
		goto close_service;

	alarmd_alarm forward={.unix_sec=time(NULL)+300,.name="fail-forward"};
	if(!check(!alarmd_service_set(&service,&forward),"RTC failure test queues the forward alarm"))
		goto close_service;
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"RTC failure test drains setup events");
	check(read_rtc_seconds(client,rtc_path,&rtc_before),
		"RTC failure test samples the RTC before the step");
	check(!inject_rtc_set_time_error(client,rtc_path,instance,EIO),
		"RTC failure test injects a set_time EIO");
	check(step_realtime(120)>=0&&time(NULL)>=original.tv_sec+119,
		"RTC failure test advances realtime");
	check(read_rtc_seconds(client,rtc_path,&rtc_after)&&
		near_seconds(rtc_after,rtc_before,10),
		"the injected RTC failure leaves RTC Time behind");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"RTC failure test dispatches the failed-sync change");
	check(!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		enabled&&service.rtc_armed&&service.rtc_deadline==forward.unix_sec&&
		near_seconds(deadline,forward.unix_sec-120,2),
		"a forward failure keeps the wake alarm in the RTC domain");
	check(alarmd_service_cancel(&service,service.alarms[0].id)==0,
		"RTC failure test disarms the forward alarm");
	check(!clock_settime(CLOCK_REALTIME,&original),
		"RTC failure test restores realtime after the forward step");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"RTC failure test drains the restore notification");

	alarmd_alarm backward={.unix_sec=time(NULL)+300,.name="fail-backward"};
	if(!check(!alarmd_service_set(&service,&backward),"RTC failure test queues the backward alarm"))
		goto close_service;
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"RTC failure test drains backward setup events");
	check(read_rtc_seconds(client,rtc_path,&rtc_before),
		"RTC failure test samples the RTC before the backward step");
	check(!inject_rtc_set_time_error(client,rtc_path,instance,EIO),
		"RTC failure test injects the backward set_time EIO");
	check(step_realtime(-120)>=0&&time(NULL)<backward.unix_sec-120,
		"RTC failure test steps realtime backward");
	check(read_rtc_seconds(client,rtc_path,&rtc_after)&&
		near_seconds(rtc_after,rtc_before,10),
		"the backward RTC failure leaves RTC Time behind");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"RTC failure test dispatches the backward change");
	check(!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		enabled&&service.rtc_armed&&service.rtc_deadline==backward.unix_sec&&
		near_seconds(deadline,backward.unix_sec+120,2),
		"a backward failure keeps the wake alarm in the RTC domain");
	check(alarmd_service_cancel(&service,service.alarms[0].id)==0,
		"RTC failure test disarms the backward alarm");
	check(!clock_settime(CLOCK_REALTIME,&original),
		"RTC failure test restores realtime after the backward step");
close_service:
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
close_client:
	ipcbus_destroy(client);
}

static void run_one_second_failure(time_t delta,const char*message){
	alarmd_service service={0};
	alarmd_service_config config={.path=TEST_RTC_STEP_FAIL_PATH};
	ipcbus_result page={0};
	int64_t instance=0,deadline=0,before_offset;
	int client=ipcbus_create(),r;
	struct timespec original;
	bool enabled=false,pending=false;
	char rtc_path[256];
	if(!check(client>=0&&!clock_gettime(CLOCK_REALTIME,&original),
		"one-second failure client opens"))goto close_client;
	ipcbus_set_timeout(client,1000);
	r=ipcbus_call_method(client,ALARMD_RTC_BUS_PATH,"ListPage",NULL,&page);
	ipcbus_view entries=ipcbus_view_get(page.value,"entries");
	const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL);
	bool found=!r&&!page.status&&path&&strlcpy(rtc_path,path,sizeof(rtc_path))<sizeof(rtc_path);
	ipcbus_result_release(client,&page);
	if(!check(found,"one-second failure finds a provider"))goto close_client;
	if(!check(!ipcbus_read_property(client,rtc_path,"Instance",&page)&&
		ipcbus_view_int(page.value,&instance),"one-second failure reads the instance"))
		goto close_client;
	ipcbus_result_release(client,&page);
	if(!check(!alarmd_service_init(&service,&config)&&
		!alarmd_service_open_rtc(&service,rtc_path),
		"one-second failure service opens"))goto close_client;
	alarmd_alarm alarm={.unix_sec=time(NULL)+300,.name="one-second"};
	if(!check(!alarmd_service_set(&service,&alarm)&&
		alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"one-second failure alarm is armed"))goto close_service;
	before_offset=service.rtc_offset;
	check(!inject_rtc_set_time_error(client,rtc_path,instance,EIO),
		"one-second failure injects set_time EIO");
	check(step_realtime(delta)>=0,"one-second failure steps realtime");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0,
		"one-second failure dispatches the change");
	check(service.rtc_offset!=before_offset&&service.rtc_armed&&
		!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		enabled&&deadline==service.rtc_hw_deadline&&
		deadline==alarm.unix_sec+service.rtc_offset&&
		(delta>0?service.rtc_offset<before_offset:service.rtc_offset>before_offset),
		message);
	check(alarmd_service_cancel(&service,service.alarms[0].id)==0,
		"one-second failure disarms the alarm");
	check(!clock_settime(CLOCK_REALTIME,&original),
		"one-second failure restores realtime");
close_service:
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
close_client:
	ipcbus_destroy(client);
}

static void test_rtc_one_second_failure(void){
	run_one_second_failure(1,"a failed +1 second step refreshes the RTC offset");
	run_one_second_failure(-1,"a failed -1 second step refreshes the RTC offset");
}

static void test_timerfd_cancel_on_set(void){
	int fd=timerfd_create(CLOCK_REALTIME,TFD_NONBLOCK|TFD_CLOEXEC);
	int block_fd=-1,ready[2]={-1,-1};
	struct timespec original={0},later={0};
	struct itimerspec spec={0};
	struct itimerspec remaining={0};
	struct pollfd pfd={.fd=fd,.events=POLLIN};
	uint64_t expirations=0;
	bool armed=false,expired=false,stepped=false,second_stepped=false,
		blocked_stepped=false;
	ssize_t result=-1;
	int saved=0;
	pid_t child=-1;
	if(!check(fd>=0&&!clock_gettime(CLOCK_REALTIME,&original),
		"timerfd cancel service opens"))goto out;
	spec.it_value=original;
	spec.it_value.tv_nsec+=50000000;
	if(spec.it_value.tv_nsec>=1000000000){
		spec.it_value.tv_sec++;
		spec.it_value.tv_nsec-=1000000000;
	}
	spec.it_interval.tv_sec=60;
	armed=!timerfd_settime(fd,TFD_TIMER_ABSTIME|TFD_TIMER_CANCEL_ON_SET,
		&spec,NULL);
	check(armed,"arm an absolute realtime CANCEL_ON_SET timerfd");
	if(!armed)goto out;
	expired=armed&&poll(&pfd,1,1000)==1;
	check(expired,
		"an absolute realtime periodic timer expires before the clock step");
	if(!expired)goto out;
	if(!check(!clock_gettime(CLOCK_REALTIME,&later),
		"read realtime after the periodic timer expires"))goto out;
	later.tv_sec++;
	stepped=!clock_settime(CLOCK_REALTIME,&later);
	check(stepped&&poll(&pfd,1,0)==1,"a realtime step makes the expired timerfd ready");
	errno=0;
	result=read(fd,&expirations,sizeof(expirations));
	saved=errno;
	check(result<0&&saved==ECANCELED,
		"a CANCEL_ON_SET timerfd reports ECANCELED after a clock step");
	check(!timerfd_gettime(fd,&remaining)&&remaining.it_interval.tv_sec==60&&
		(remaining.it_value.tv_sec||remaining.it_value.tv_nsec),
		"ECANCELED keeps a periodic timer armed");
	errno=0;
	check(read(fd,&expirations,sizeof(expirations))<0&&errno==EAGAIN,
		"ECANCELED clears expired timer ticks");
	later=original;
	later.tv_sec+=2;
	second_stepped=!clock_settime(CLOCK_REALTIME,&later);
	check(second_stepped&&poll(&pfd,1,0)==1,
		"a second realtime step keeps the timerfd ready");
	errno=0;
	result=read(fd,&expirations,sizeof(expirations));
	saved=errno;
	check(result<0&&saved==ECANCELED,
		"two consecutive clock steps each cancel the timerfd");
	if(!check(!pipe(ready),"create the blocked timer reader pipe"))goto out;
	block_fd=timerfd_create(CLOCK_REALTIME,TFD_CLOEXEC);
	if(!check(block_fd>=0,"create the blocked timer reader"))goto out;
	child=fork();
	if(!check(child>=0,"start the blocked timer reader"))goto out;
	if(!child){
		uint64_t blocked_expirations;
		int code;
		ssize_t bytes=read(block_fd,&blocked_expirations,
			sizeof(blocked_expirations));
		code=bytes<0&&errno==ECANCELED?0:1;
		(void)write(ready[1],&code,sizeof(code));
		_exit(code);
	}
	usleep(100000);
	spec.it_value=original;
	spec.it_value.tv_sec+=600;
	check(!timerfd_settime(block_fd,TFD_TIMER_ABSTIME|TFD_TIMER_CANCEL_ON_SET,
		&spec,NULL),"enable CANCEL_ON_SET after the reader blocks");
	later=original;
	later.tv_sec+=120;
	blocked_stepped=!clock_settime(CLOCK_REALTIME,&later);
	int reader_code=1;
	struct pollfd reader_poll={.fd=ready[0],.events=POLLIN};
	int reader_status=blocked_stepped?poll(&reader_poll,1,5000):0;
	bool reader_done=reader_status==1&&
		read(ready[0],&reader_code,sizeof(reader_code))==
		(ssize_t)sizeof(reader_code);
	check(blocked_stepped&&reader_done&&reader_code==0,
		"a blocked reader wakes when CANCEL_ON_SET is enabled then stepped");
	if(child>0){
		if(!reader_done)kill(child,SIGKILL);
		waitpid(child,NULL,0);child=-1;
	}
out:
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
	if(ready[0]>=0)close(ready[0]);
	if(ready[1]>=0)close(ready[1]);
	if(block_fd>=0)close(block_fd);
	if(fd>=0){
		if(stepped||second_stepped||blocked_stepped)
			(void)clock_settime(CLOCK_REALTIME,&original);
		close(fd);
	}
}

static void test_rtc_clock_step(void){
	alarmd_service service;
	alarmd_service_config config={.path=TEST_VALIDATE_PATH};
	ipcbus_result page={0};
	test_events events={0};
	unsigned changes=0;
	bool enabled=false,pending=false;
	int64_t deadline=0,rtc_before,rtc_after;
	int client=ipcbus_create(),changed=-1,watch=-1;
	struct timespec original;
	char rtc_path[256];
	if(!check(client>=0,"clock step client opens"))return;
	ipcbus_set_timeout(client,1000);
	int r=ipcbus_call_method(client,ALARMD_RTC_BUS_PATH,"ListPage",NULL,&page);
	ipcbus_view entries=ipcbus_view_get(page.value,"entries");
	const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(entries,0),"path"),NULL);
	bool found=!r&&!page.status&&path&&strlcpy(rtc_path,path,sizeof(rtc_path))<sizeof(rtc_path);
	ipcbus_result_release(client,&page);
	if(!check(found&&!clock_gettime(CLOCK_REALTIME,&original),
		"clock step finds the guest RTC and samples realtime"))goto close_client;
	if(!check(!alarmd_service_init(&service,&config),"clock step initializes alarmd"))
		goto close_client;
	if(!check(!alarmd_service_open_rtc(&service,rtc_path),"clock step opens alarmd against the guest RTC"))
		goto close_service;
	changed=ipcbus_subscribe(client,rtc_path,"Changed",count_time_change,&changes);
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(changed>=0&&watch>=0,"watch RTC clock changes and alarmd events"))goto close_service;

	time_t now=time(NULL);
	alarmd_alarm first={.unix_sec=now+60,.name="step-due"};
	alarmd_alarm next={.unix_sec=now+240,.name="step-next"};
	if(!check(!alarmd_service_set(&service,&first)&&!alarmd_service_set(&service,&next),
		"queue absolute alarms around the forward step"))goto close_service;
	/* SetAlarm also queues RTC events. Dispatch those while both alarms are future. */
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0&&service.count==2,
		"dispatch RTC setup events before stepping realtime");
	uint64_t id=service.alarms[0].id;
	check(step_realtime(120)>=0&&time(NULL)>=first.unix_sec,
		"clock_adjtime advances realtime past the first deadline");
	check(rtc_follows_realtime(client,rtc_path),"a forward ADJ_SETOFFSET synchronizes RTC Time");
	/* Dispatch only RTC messages here so the regular tick cannot mask a missing signal. */
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0&&service.count==1&&
		service.alarms[0].unix_sec==next.unix_sec&&ipcbus_poll(client,0)>=0&&
		events.count==1&&events.id==id,
		"the time step immediately fires the elapsed alarm through alarmd");
	check(changes==1,"the forward step publishes one RTC time change");
	check(!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		enabled&&!pending&&deadline==service.rtc_hw_deadline,
		"the RTC is armed for the next absolute deadline");

	check(step_realtime(-120)>=0&&time(NULL)<first.unix_sec,"clock_adjtime steps realtime backward");
	check(rtc_follows_realtime(client,rtc_path),"a backward ADJ_SETOFFSET synchronizes RTC Time");
	check(alarmd_backend_rtc_poll(service.backend_opaque)>=0&&ipcbus_poll(client,0)>=0&&
		changes==2&&events.count==1&&service.count==1&&
		!alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline)&&
		enabled&&!pending&&deadline==service.rtc_hw_deadline,
		"the backward step notifies alarmd and preserves the next deadline");

	while(service.count)
		if(!check(!alarmd_service_cancel(&service,service.alarms[0].id),
			"cancel an alarm left by the clock step test"))break;
	/* The guest PL031 cannot store a negative time. Realtime still steps. */
	bool sampled=read_rtc_seconds(client,rtc_path,&rtc_before);
	unsigned previous_changes=changes;
	check(step_realtime(-time(NULL)-120)>=0&&time(NULL)<0,
		"clock_adjtime applies the step even when the RTC rejects it");
	check(sampled&&read_rtc_seconds(client,rtc_path,&rtc_after)&&rtc_after>=rtc_before&&
		ipcbus_poll(client,0)>=0&&changes==previous_changes+1,
		"an RTC write failure still publishes the realtime change");
	check(!clock_settime(CLOCK_REALTIME,&original),"restore the guest clock after testing steps");
close_service:
	if(watch>=0)ipcbus_close(watch);
	if(changed>=0)ipcbus_close(changed);
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
close_client:
	ipcbus_destroy(client);
}

static void test_inactive_future_alarm(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60};
	strcpy(alarm.name,"future");
	check(alarmd_service_init(&service,&config)==0&&alarmd_service_open(&service)==0,
		"inactive future service opens");
	check(alarmd_service_set(&service,&alarm)==0&&service.count==1,
		"inactive future alarm is queued");
	rtc.enabled=false;
	rtc.pending=false;
	rtc.unix_sec=0;
	check(alarmd_service_tick(&service)==0&&service.count==1,
		"an inactive future RTC alarm does not fire");
	check(alarmd_service_destroy(&service)==0,"inactive future service closes");
}

static void test_legacy_state_permissions(void){
	const char dir[]="/tmp/alarmd-legacy-r5";
	const char state[]="/tmp/alarmd-legacy-r5/state";
	const char contents[]="ALARM1 0 1 0\n";
	alarmd_service service;
	alarmd_service_config config={.path=TEST_VALIDATE_PATH,.state_path=state};
	if(!check(!mkdir(dir,0755)&&!chmod(dir,0755),"create legacy state directory"))return;
	int fd=open(state,O_WRONLY|O_CREAT|O_EXCL,0644);
	if(!check(fd>=0,"create legacy state file"))return;
	check(write(fd,contents,sizeof(contents)-1)==sizeof(contents)-1&&
		!fchmod(fd,0644)&&!close(fd),"write world-readable legacy state");
	check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"legacy state loads during service startup");
	struct stat st;
	check(!stat(dir,&st)&&st.st_uid==0&&(st.st_mode&07777)==0700,
		"startup repairs the legacy state directory to root 0700");
	check(!stat(state,&st)&&st.st_uid==0&&(st.st_mode&07777)==0600,
		"startup repairs the legacy state file to root 0600");
	pid_t child=fork();
	if(!child){
		if(setgid(65534)||setuid(65534))_exit(2);
		int unprivileged=open(state,O_RDONLY);
		_exit(unprivileged<0&&errno==EACCES?0:1);
	}
	int status;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a separate uid cannot read the legacy state after startup");
	alarmd_service_destroy(&service);
	unlink(state);
	rmdir(dir);
}

typedef struct prefix_events{
	unsigned count;
	alarmd_alarm alarm;
}prefix_events;

static void prefix_event_cb(int bus,int subscription,const ipcbus_message*message,void*userdata){
	prefix_events*events=userdata;
	alarmd_alarm alarm;
	(void)bus,(void)subscription;
	if(message->type!=IPCBUS_MSG_EVENT||
		ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP)return;
	if(alarmd_alarm_read(message->value,&alarm))return;
	events->count++;
	events->alarm=alarm;
}

static int write_expired_state(const char*path,int64_t deadline){
	alarmd_service writer={0};
	alarmd_service_config config={.path=TEST_VALIDATE_PATH};
	int r=alarmd_service_clear_state(path);
	if(!r)r=alarmd_service_init(&writer,&config);
	if(!r){
		writer.alarms=calloc(1,sizeof(*writer.alarms));
		if(!writer.alarms)r=ENOMEM;
		else{
			writer.count=1;
			writer.next_id=2;
			writer.sequence=1;
			writer.alarms[0]=(alarmd_alarm){
				.id=1,
				.owner_uid=0,
				.unix_sec=deadline,
				.created_unix_sec=deadline-1,
				.sequence=1,
			};
			strcpy(writer.alarms[0].name,"expired-boot");
			r=alarmd_service_save_state(&writer,path);
		}
	}
	alarmd_service_destroy(&writer);
	return r;
}

static void test_alarms_property(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	alarmd_alarm first={.unix_sec=time(NULL)+60,.name="first"};
	alarmd_alarm second={.unix_sec=time(NULL)+120,.name="second"};
	alarmd_alarm items[2];
	ipcbus_result result={0};
	size_t count=0;
	int64_t number;
	int client=ipcbus_create();
	if(!check(client>=0&&!alarmd_service_init(&service,&config)&&
		!alarmd_service_open(&service),
		"alarms property service opens"))goto out;
	check(!alarmd_service_set(&service,&first)&&!alarmd_service_set(&service,&second),
		"alarms property service queues two alarms");
	check(!alarmd_client_list(client,config.path,items,2,&count)&&count==2&&
		!strcmp(items[0].name,"first")&&!strcmp(items[1].name,"second"),
		"Alarms property returns the sorted queue");
	check(!ipcbus_read_property(client,config.path,"Capabilities",&result)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"granularity_sec"),&number)&&
		number==1&&
		ipcbus_view_int(ipcbus_view_get(result.value,"range_min_sec"),&number)&&
		number==0&&
		ipcbus_view_int(ipcbus_view_get(result.value,"range_max_sec"),&number)&&
		number==ALARMD_RTC_MAX_SEC,
		"Capabilities property reports RTC granularity and range");
	ipcbus_result_release(client,&result);
	check(ipcbus_call_method(client,config.path,"List",NULL,&result)<0,
		"List method was replaced by the Alarms property");
	ipcbus_result_release(client,&result);
	check(!alarmd_service_cancel(&service,items[0].id)&&
		!alarmd_client_list(client,config.path,items,2,&count)&&count==1&&
		!strcmp(items[0].name,"second"),
		"Alarms property updates after Cancel");
out:
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_capabilities_range(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	int64_t now=time(NULL);
	alarmd_alarm outside={.unix_sec=now+30,.name="outside"};
	alarmd_alarm inside={.unix_sec=now+125,.name="inside"};
	ipcbus_result result={0};
	int64_t number;
	int client=ipcbus_create();
	if(!check(client>=0&&!alarmd_service_init(&service,&config),
		"capabilities range service initializes"))goto out;
	service.rtc_granularity_sec=60;
	service.rtc_range_min_sec=now+60;
	service.rtc_range_max_sec=now+7200;
	if(!check(!alarmd_service_open(&service),"capabilities range service opens"))goto out;
	check(!ipcbus_read_property(client,config.path,"Capabilities",&result)&&
		ipcbus_view_int(ipcbus_view_get(result.value,"granularity_sec"),&number)&&
		number==60&&
		ipcbus_view_int(ipcbus_view_get(result.value,"range_min_sec"),&number)&&
		number==now+60&&
		ipcbus_view_int(ipcbus_view_get(result.value,"range_max_sec"),&number)&&
		number==now+7200,
		"alarmd Capabilities exposes backend granularity and range");
	ipcbus_result_release(client,&result);
	check(alarmd_service_set(&service,&outside)==ERANGE&&service.count==0,
		"an alarm outside the RTC range is rejected");
	check(!alarmd_service_set(&service,&inside)&&service.count==1&&
		service.rtc_armed&&service.rtc_hw_deadline%60==0&&rtc.unix_sec%60==0,
		"an in-range alarm is aligned to the RTC granularity");
out:
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
}

static void test_arm_due_race(void){
	fake_rtc rtc={.enable_offset_jump=5};
	alarmd_service service={0};
	struct timespec original={0},future={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_time_backend,.backend_opaque=&rtc
	};
	alarmd_alarm alarm={.unix_sec=time(NULL)+3,.name="arm-race"};
	check(!clock_gettime(CLOCK_REALTIME,&original),
		"arm race samples realtime");
	check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"arm race service opens");
	check(!alarmd_service_set(&service,&alarm)&&service.count==1&&
		service.rtc_due_deadline==alarm.unix_sec,
		"arming rereads RTC time and schedules an already reached target for recheck");
	check(!alarmd_service_tick(&service)&&service.count==1,
		"an RTC target reached ahead of wall time does not fire the alarm early");
	future.tv_sec=alarm.unix_sec+1;
	check(!clock_settime(CLOCK_REALTIME,&future)&&
		!alarmd_service_tick(&service)&&service.count==0,
		"the alarm fires after its wall deadline");
	alarmd_service_destroy(&service);
	(void)clock_settime(CLOCK_REALTIME,&original);
}

static volatile sig_atomic_t idle_signal_seen;
static void idle_signal_handler(int signal_number){
	(void)signal_number;
	idle_signal_seen=1;
}

static void test_idle_no_poll(void){
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.backend=&fake_backend,.backend_opaque=&rtc
	};
	struct sigaction action={0},old={0};
	pid_t timer=-1;
	int r;
	if(!check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"idle poll service opens"))return;
	reset_fake_backend();
	idle_signal_seen=0;
	action.sa_handler=idle_signal_handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags=0;
	check(!sigaction(SIGALRM,&action,&old),"install idle signal handler");
	timer=fork();
	if(!timer){
		usleep(1200000);
		(void)kill(getppid(),SIGALRM);
		_exit(0);
	}
	check(timer>0,"start idle wake timer child");
	r=alarmd_service_step(&service,-1);
	if(timer>0){
		(void)kill(timer,SIGKILL);
		(void)waitpid(timer,NULL,0);
	}
	(void)sigaction(SIGALRM,&old,NULL);
	check(r==0&&idle_signal_seen&&fake_read_calls==0&&!service.retry_ms,
		"idle step waits forever without RTC RPCs");
	alarmd_service_destroy(&service);
	if(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)){
		reset_fake_backend();
		idle_signal_seen=0;
		check(!sigaction(SIGALRM,&action,&old),"reinstall idle signal handler");
		timer=fork();
		if(!timer){
			usleep(300000);
			(void)kill(getppid(),SIGALRM);
			_exit(0);
		}
		check(timer>0,"start short idle wake timer child");
		r=alarmd_service_step(&service,-1);
		if(timer>0){
			(void)kill(timer,SIGKILL);
			(void)waitpid(timer,NULL,0);
		}
		(void)sigaction(SIGALRM,&old,NULL);
		check(r==0&&idle_signal_seen&&fake_read_calls==0,
			"idle step remains event-driven after a short wake");
		alarmd_service_destroy(&service);
	}
}

static void test_boot_overdue_delivery(void){
	const char*path="/tmp/alarmd-selftest/boot-overdue";
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_BOOT_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	prefix_events events={0};
	int client=ipcbus_create(),subscription=-1;
	if(!check(client>=0&&write_expired_state(path,time(NULL)-5)==0,
		"expired boot state is staged"))goto out;
	subscription=ipcbus_subscribe_prefix(client,TEST_BOOT_PATH,prefix_event_cb,&events);
	if(!check(subscription>=0,"prefix subscriber watches before service start"))goto out;
	check(!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service),
		"service opens with an expired alarm");
	(void)ipcbus_poll(client,0);
	check(events.count==1&&!strcmp(events.alarm.name,"expired-boot")&&service.count==0,
		"an expired boot alarm is delivered after the Events channel exists");
out:
	if(subscription>=0)ipcbus_close(subscription);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_service_clear_state(path);
}

static void test_fire_at_least_once(void){
	const char*path="/tmp/alarmd-selftest/at-least-once";
	fake_rtc rtc={0};
	alarmd_service service={0};
	alarmd_service_config config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	test_events events={0};
	alarmd_alarm alarm={.unix_sec=time(NULL)+60,.name="at-least-once"};
	int client=ipcbus_create(),watch=-1;
	if(!check(client>=0&&alarmd_service_clear_state(path)==0&&
		!alarmd_service_init(&service,&config)&&!alarmd_service_open(&service)&&
		!alarmd_service_set(&service,&alarm),
		"at-least-once service stages an alarm"))goto out;
	watch=alarmd_client_watch(client,config.path,test_event,&events);
	if(!check(watch>=0,"at-least-once client watches Events"))goto out;
	service.state_path="/tmp/alarmd-selftest/no-such-dir/state";
	service.alarms[0].unix_sec=time(NULL)-1;
	int r=alarmd_service_tick(&service);
	int commit_error=alarmd_service_consume_error(&service);
	(void)ipcbus_poll(client,0);
	check(r==ENOENT&&commit_error==ENOENT&&service.count==1&&events.count==1,
		"the event is sent before a failed state commit");
	service.state_path=path;
	check(!alarmd_service_tick(&service)&&service.count==0,
		"a later retry commits the alarm after at-least-once redelivery");
	(void)ipcbus_poll(client,0);
	check(events.count==2,"a commit retry delivers the alarm again");
out:
	if(watch>=0)ipcbus_close(watch);
	if(client>=0)ipcbus_destroy(client);
	alarmd_service_destroy(&service);
	alarmd_service_clear_state(path);

	memset(&service,0,sizeof(service));
	alarmd_service_config send_config={
		.path=TEST_PROPS_PATH,.backend=&fake_backend,.backend_opaque=&rtc,
		.state_path=path
	};
	alarmd_alarm send_alarm={.unix_sec=time(NULL)+60,.name="send-fail"};
	if(!check(!alarmd_service_clear_state(path)&&
		!alarmd_service_init(&service,&send_config)&&
		!alarmd_service_open(&service)&&!alarmd_service_set(&service,&send_alarm),
		"send failure service stages an alarm"))return;
	if(service.events>=0)ipcbus_close(service.events);
	service.events=-1;
	service.alarms[0].unix_sec=time(NULL)-1;
	check(!alarmd_service_tick(&service)&&service.count==1&&
		!service.pending_error&&service.alarms[0].retry_ms,
		"a failed Events send leaves the alarm queued for retry");
	alarmd_service_destroy(&service);
	alarmd_service_clear_state(path);
}

static void test_missing_state_volume(void){
	fake_rtc rtc={.enabled=true,.unix_sec=time(NULL)+3600};
	alarmd_service service;
	alarmd_service_config config={
		.path=TEST_VALIDATE_PATH,.state_path=ALARMD_STATE_PATH,
		.backend=&fake_backend,.backend_opaque=&rtc,
	};
	if(!check((!mkdir(ALARMD_STATE_MOUNT,0755)||errno==EEXIST)&&
		(!mkdir(ALARMD_STATE_PARENT,0700)||errno==EEXIST)&&
		(!mkdir(ALARMD_STATE_PARENT "/alarmd",0700)||errno==EEXIST),
		"create volatile state directory without a mount"))return;
	int r=alarmd_service_init(&service,&config);
	if(!r)r=alarmd_service_open(&service);
	check(r==ENODEV&&service.storage_error&&rtc.enabled&&service.bus<0,
		"missing persistent storage keeps the service offline and leaves the RTC armed");
	alarmd_service_destroy(&service);
	rmdir(ALARMD_STATE_PARENT "/alarmd");
	rmdir(ALARMD_STATE_PARENT);
}

static __attribute__((noinline)) int reboot_test(const char*cmdline){
	bool readback=strstr(cmdline,"alarmd-recover")!=NULL;
	const char *name="across-reboot";
	alarmd_service service;
	alarmd_service_config config={.path=TEST_VALIDATE_PATH,.state_path=ALARMD_STATE_PATH};
	static char unit[2048],mounts[4096];
	memset(unit,0,sizeof(unit));
	memset(mounts,0,sizeof(mounts));
	int fd=open("/kifs/etc/esysmgr/units/alarmd.yaml",O_RDONLY|O_CLOEXEC);
	ssize_t bytes=fd>=0?read(fd,unit,sizeof(unit)-1):-1;
	if(fd>=0)close(fd);
	check(bytes>0&&strstr(unit,"wanted-by: [base]")&&
		strstr(unit,"requires: [base, dropbox-storage-ready]")&&
		strstr(unit,"after: [base, dropbox-storage-ready]")&&
		!strstr(unit,"conditions:")&&!strstr(unit,"bus-object:")&&
		strstr(unit,"mode: failed")&&strstr(unit,"delay: 30")&&
		strstr(unit,"limit: 5")&&strstr(unit,"interval: 3600")&&
		strstr(unit,"starting: 30")&&strstr(unit,"user: root")&&
		!strstr(unit,"alarmd-state"),
		"shipped alarmd unit uses the storage gate and bounded restart policy");
	check(access("/kifs/etc/esysmgr/units/alarmd-state.yaml",F_OK)<0&&errno==ENOENT,
		"shipped KIFS has no independent alarmd state mount unit");
	int r=mkdir(ALARMD_STATE_MOUNT,0755);
	if(!check(!r||errno==EEXIST,"create state volume mountpoint"))goto done;
	r=mount("/dev/vda3",ALARMD_STATE_MOUNT,"ext4",MS_NODEV|MS_NOSUID,"rw");
	if(r)fprintf(stderr,"alarmd reboot: mount: %s\n",strerror(errno));
	if(!check(!r,"mount the same persistent ext4 state volume on this boot"))goto done;
	fd=open("/proc/self/mounts",O_RDONLY|O_CLOEXEC);
	bytes=fd>=0?read(fd,mounts,sizeof(mounts)-1):-1;
	if(fd>=0)close(fd);
	check(bytes>0&&strstr(mounts,"/dev/vda3 /data ext4 "),
		"formal boot storage is mounted at /data before alarmd starts");
	r=alarmd_service_init(&service,&config);
	if(!r)r=alarmd_service_open_rtc(&service,ALARMD_RTC_BUS_PATH);
	if(r)fprintf(stderr,"alarmd reboot: open service: %s\n",strerror(r));
	if(check(!r,"open alarm service after the persistent volume is mounted")){
		if(readback){
			bool enabled=false,pending=false;
			int64_t deadline=0;
			r=alarmd_backend_rtc_read(service.backend_opaque,&enabled,&pending,&deadline);
			check(!r&&enabled&&service.count==1&&service.alarms[0].id==1&&
					!strcmp(service.alarms[0].name,name)&&service.rtc_armed&&
					deadline==service.rtc_hw_deadline,
				"fresh boot restores the committed alarm and programs the RTC");
		}else{
			alarmd_alarm alarm={.unix_sec=time(NULL)+3600};
			strcpy(alarm.name,name);
			check(!service.count&&!alarmd_service_set(&service,&alarm)&&service.count==1,
				"first boot accepts an alarm on the persistent volume");
		}
	}
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	check(!umount(ALARMD_STATE_MOUNT),"unmount the state volume before guest poweroff");
	rmdir(ALARMD_STATE_PARENT "/alarmd");
	rmdir(ALARMD_STATE_PARENT);
done:
	if(!failed)printf("alarmd reboot %s passed\n",readback?"recovery":"write");
	return failed?1:0;
}

static void cleanup_test_dir(const char*path){
	static const char*const names[]={
		"arm-generation-state","at-least-once","bad-state","bad-state.bad",
		"boot-overdue","cancel-state","fired-state","fired-state.bad",
		"format-state","rearm-state","restart-state","rollback-state",
		"state","state.bad","transaction",NULL
	};
	char full[512];
	for(size_t index=0;names[index];index++){
		if(snprintf(full,sizeof(full),"%s/%s",path,names[index])>=(int)sizeof(full))
			continue;
		unlink(full);
		rmdir(full);
	}
	rmdir(path);
}

typedef void(*alarmd_test_fn)(void);
static __attribute__((noinline)) void alarmd_run_tests(void){
	static const alarmd_test_fn tests[]={
		test_fake_backend,test_client_api,test_alarms_property,
		test_capabilities_range,test_cross_uid_event_denied,test_rtc_backend,
		test_invalid_requests,test_schedule_rules,test_pending_latch_clear,
		test_rollback_same_deadline,test_earlier_rollback,
		test_cancel_transaction,test_cancel_failure_state,
		test_two_alarm_consecutive_ticks,test_event_read_error,test_error_latch,
		test_reprogram_rollback,test_clock_realign,test_restart_recovery,
		test_restart_recovery_rtc_rearm,test_restart_arm_generation,
		test_restart_recovery_state,test_rollback_failure_state,
		test_fired_state_recovery,test_overdue_batch,test_arm_due_race,
		test_idle_no_poll,test_boot_overdue_delivery,test_fire_at_least_once,
		test_bad_state_recovery,test_legacy_state_permissions,
		test_missing_state_volume,test_state_transactions,test_state_format,
		test_method_modes,test_startup_pipe,test_inactive_future_alarm,
		test_rtc_process,test_timerfd_cancel_on_set,test_rtc_clock_step,
		test_rtc_clock_step_failure,test_rtc_one_second_failure,
		test_delayed_alarm_event,test_stale_alarm_generation,
		test_same_alarm_rearm_generation,test_changed_lost_refresh,
		test_alarm_lost_resync,test_rtc_backend_recover,
		test_read_error_software_delivery,test_retry_no_busy_poll,
		test_retry_backoff_and_log,test_enable_failure_retries,
		test_permanent_error_fallback,
		test_request_error_does_not_demote_rtc,test_early_alarm_event_ignored,
		test_rtc_horizon_fallback,test_rtc_horizon_iterative,
		test_horizon_boundary_not_due,
		test_final_alarm_never_fires_early,test_enospc_delivery,
		test_delivery_backoff_bus_traffic,test_delivery_backoff_rtc_wake,
		test_delivery_backoff_limits,test_delivery_keeps_rtc_retry,
		test_delivery_backoff_wall_step,
		test_timerfd_only_wakeup,test_deadline_wakeup_without_rtc_event,
	};
	for(size_t index=0;index<sizeof(tests)/sizeof(*tests);index++)tests[index]();
}

int alarmd_selftest_main(int argc,char**argv){
	(void)argc,(void)argv;
	char cmdline[2048];
	int cmdfd=open("/proc/cmdline",O_RDONLY|O_CLOEXEC);
	if(cmdfd>=0){
		ssize_t bytes=read(cmdfd,cmdline,sizeof(cmdline)-1);
		close(cmdfd);
		if(bytes>0){
			cmdline[bytes]=0;
			if(strstr(cmdline,"alarmd-store")||strstr(cmdline,"alarmd-recover"))
				return reboot_test(cmdline);
		}
	}
	if(mkdir("/tmp/alarmd-selftest",0700)&&errno!=EEXIST)return 1;
	alarmd_run_tests();
	cleanup_test_dir("/tmp/alarmd-selftest");
	check(access("/tmp/alarmd-selftest",F_OK)<0&&errno==ENOENT,
		"selftest temp files are removed");
	printf("alarmd selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
