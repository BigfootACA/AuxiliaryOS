/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task-api.h>
#include"clocksource-checks.h"

extern bool clockevent_test_snapshot(uint64_t*,uint64_t*,uint64_t*);

static uint64_t fake_raw;
static clocksource*source_before_fake;
static clocksource test_source;

typedef struct clocksource_read_race{
	bool started;
	bool stop;
	bool failed;
}clocksource_read_race;

static uint64_t fake_read(clocksource*source){
	(void)source;
	return __atomic_load_n(&fake_raw,__ATOMIC_RELAXED);
}

static uint64_t reference_milliseconds(uint64_t start,uint64_t end){
	uint64_t ticks=(end-start)&source_before_fake->mask;
	uint64_t frequency=source_before_fake->frequency;
	return ticks/frequency*1000+(ticks%frequency)*1000/frequency;
}

static uint64_t observed_ns(void){
	timespec ts;
	if(!timer_read_timespec(&ts))
		panic("selftest clocksource observation failed: last state=no timespec");
	return (uint64_t)ts.tv_sec*1000000000+(uint64_t)ts.tv_nsec;
}

static int clocksource_read_worker(void*arg){
	clocksource_read_race*race=arg;
	uint64_t reference=source_before_fake->read(source_before_fake);
	uint64_t previous=timer_read_milliseconds();
	timespec previous_ts,now_ts;
	bool have_ts=timer_read_timespec(&previous_ts);
	selftest_wait wait=selftest_wait_begin("clocksource reader stop",__FILE__,__LINE__);
	if(!have_ts)
		__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
	__atomic_store_n(&race->started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		uint64_t reference_before=source_before_fake->read(source_before_fake);
		uint64_t now=timer_read_milliseconds();
		uint64_t reference_after=source_before_fake->read(source_before_fake);
		if(now<previous||now-previous>reference_milliseconds(reference,reference_after)+4296)
			__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
		previous=now;
		reference=reference_before;
		if(!timer_read_timespec(&now_ts))
			__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
		else{
			if(have_ts&&(now_ts.tv_sec<previous_ts.tv_sec||
				(now_ts.tv_sec==previous_ts.tv_sec&&
				now_ts.tv_nsec<previous_ts.tv_nsec)))
				__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
			previous_ts=now_ts;
			have_ts=true;
		}
		selftest_wait_check(&wait,true,"stop=%u failed=%u last_ms=%llu",
			race->stop,race->failed,(unsigned long long)now);
		task_yield();
	}
	return 0;
}

static bool time_advances(void){
	uint64_t before=timer_read_milliseconds();
	selftest_wait wait=selftest_wait_begin("clocksource milliseconds advance",__FILE__,__LINE__);
	uint64_t now;
	while((now=timer_read_milliseconds())<=before){
		selftest_wait_check(&wait,true,"before_ms=%llu now_ms=%llu",
			(unsigned long long)before,(unsigned long long)now);
		task_yield();
	}
	return true;
}

static uint64_t deadline_ns(uint64_t cycles,uint64_t frequency){
	return cycles/frequency*1000000000+(cycles%frequency)*1000000000/frequency;
}

static uint64_t monotonic_ns(void){
	timespec ts;
	return timer_read_timespec(&ts)?(uint64_t)ts.tv_sec*1000000000+ts.tv_nsec:0;
}

static bool pending_period_test(void){
	clockevent_device*event=clockevent_get_current();
	uint64_t frequency,tick,armed,before=monotonic_ns();
	if(!event||clockevent_start_current_cpu())return false;
	uint64_t after=monotonic_ns(),period=deadline_ns(event->tick_cycles,event->frequency);
	if(!clockevent_test_snapshot(&frequency,&tick,&armed))return false;
	tick=deadline_ns(tick,frequency);
	armed=deadline_ns(armed,frequency);
	return tick+1>=before+period&&tick<=after+period+1&&armed==tick;
}

static bool pending_deadline_test(void){
	clocksource source={
		.name="clocksource-pending-deadline",.read=fake_read,
		.frequency=1000000000,.rating=UINT32_MAX,.mask_bits=32,
	};
	uint64_t before_freq,before_tick,before_armed,after_freq,after_tick,after_armed;
	uintn_t flags=irq_save();
	bool success=true,registered=false;
	if(!clockevent_test_snapshot(&before_freq,&before_tick,&before_armed))goto out;
	success=pending_period_test();
	if(!success)goto out;
	clockevent_test_snapshot(&before_freq,&before_tick,&before_armed);
	__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
	registered=!clocksource_register(&source);
	success=registered&&clockevent_test_snapshot(&after_freq,&after_tick,&after_armed);
	if(success){
		uint64_t tick=deadline_ns(before_tick,before_freq),armed=deadline_ns(before_armed,before_freq);
		uint64_t next_tick=deadline_ns(after_tick,after_freq),next_armed=deadline_ns(after_armed,after_freq);
		success=next_tick>=tick-1&&next_tick<=tick+1&&next_armed>=armed-1&&next_armed<=armed+1;
	}
	if(success)success=pending_period_test();
	if(registered&&clocksource_unregister(&source))success=false;
	if(registered)clockevent_start_current_cpu();
out:
	irq_restore(flags);
	if(!success)log_error("FAIL: clocksource switch preserves pending tick and wake deadlines");
	return success;
}

static int run(void){
	if(clocksource_wrap_test(0xffffffff,1,0xffffffff)!=
		0x100000001)return EIO;
	if(clocksource_wrap_test(1,0xfffffffe,0xffffffff)!=
		0xfffffffe)return EIO;
	if(timer_timespec_ms(2,500000)!=2001)return EIO;
	if(timer_timespec_ms(INT64_MAX,999999999)!=UINT64_MAX)return EIO;
	if(timer_timeval_ms(INT64_MAX,999999)!=UINT64_MAX)return EIO;
	{
		bool before,active,registered,removed,during;
		int r;
		source_before_fake=clocksource_get_current();
		if(!source_before_fake)return EIO;
		before=time_advances();
		test_source=(clocksource){
			.name="clocksource-1hz-low-rating",.read=fake_read,
			.frequency=1,.rating=0,.mask_bits=32,
		};
		__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
		r=clocksource_register(&test_source);
		registered=!r&&test_source.registered;
		active=clocksource_get_current()==source_before_fake;
		during=time_advances();
		r=registered?clocksource_unregister(&test_source):r;
		removed=!r&&!test_source.registered;
		if(!before||!registered||!active||!during||!removed||
			clocksource_get_current()!=source_before_fake||!time_advances())
			return EIO;
	}
	if(!pending_deadline_test())return EIO;
	{
		clocksource source={
		.name="clocksource-32-wrap",.read=fake_read,
			.frequency=1000000000,.rating=UINT32_MAX,.mask_bits=32,
		};
		clocksource_read_race race={0};
		task*reader;
		uint64_t base=0,fake_ms=0;
		int failed=0,joined;
		bool registered=false;
		reader=task_create_kernel_ex("clocksource-read-race",
			clocksource_read_worker,&race,TASK_PRIORITY_DEFAULT,false);
		if(!reader)return ENOMEM;
		if(task_start(reader)){
			task_free(reader);
			return EIO;
		}
		selftest_wait_while_state(!__atomic_load_n(&race.started,__ATOMIC_ACQUIRE),
			"reader_started=%u",__atomic_load_n(&race.started,__ATOMIC_ACQUIRE))
			task_yield();
		task_msleep(1);
		__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
		uint64_t reference=source_before_fake->read(source_before_fake);
		uint64_t before_ns=observed_ns();
		if(clocksource_register(&source))failed=1;
		else{
			registered=true;
			if(clocksource_get_current()!=&source)failed=1;
			base=clocksource_elapsed();
			uint64_t frozen_ns=observed_ns();
			uint64_t native=source_before_fake->read(source_before_fake);
			uint64_t quantum=(1000000000+source_before_fake->frequency-1)/source_before_fake->frequency;
			uint64_t ticks=(native-reference)&source_before_fake->mask;
			if(frozen_ns!=base||!clocksource_test_bracket(before_ns,frozen_ns,
				clocksource_test_nanoseconds(ticks,source_before_fake->frequency),quantum))failed=1;
			__atomic_store_n(&fake_raw,0xffffffff,__ATOMIC_RELAXED);
			if(clocksource_elapsed()!=base+0xfffffffe)failed=1;
			__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
			if(clocksource_elapsed()!=base+0x100000000)failed=1;
			fake_ms=timer_read_milliseconds();
			uint64_t wrapped_ns=observed_ns();
			if(!clocksource_test_wrap(base,wrapped_ns,fake_ms)){
				log_error("FAIL: fake wrap elapsed: base=%llu ns=%llu ms=%llu expected_delta=%llu",
					(unsigned long long)base,(unsigned long long)wrapped_ns,
					(unsigned long long)fake_ms,(unsigned long long)UINT64_C(0x100000000));
				failed=1;
			}
			reference=source_before_fake->read(source_before_fake);
			if(clocksource_unregister(&source))failed=1;
			else registered=false;
			if(clocksource_get_current()!=source_before_fake)failed=1;
			uint64_t restored=observed_ns();
			native=source_before_fake->read(source_before_fake);
			ticks=(native-reference)&source_before_fake->mask;
			if(!clocksource_test_bracket(wrapped_ns,restored,
				clocksource_test_nanoseconds(ticks,source_before_fake->frequency),quantum))failed=1;
		}
		if(registered&&clocksource_unregister(&source))failed=1;
		__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
		joined=selftest_task_join(reader,NULL);
		if(failed||joined||__atomic_load_n(&race.failed,__ATOMIC_ACQUIRE))
			return EIO;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(clocksource_wrap,"clocksource",
	"clocksource wraparound self test",run,SELFTEST_DEFAULT);
