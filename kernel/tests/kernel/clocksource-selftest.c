/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>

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

static int clocksource_read_worker(void*arg){
	clocksource_read_race*race=arg;
	uint64_t previous=timer_read_milliseconds();
	timespec previous_ts,now_ts;
	bool have_ts=timer_read_timespec(&previous_ts);
	if(!have_ts)
		__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
	__atomic_store_n(&race->started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		uint64_t now=timer_read_milliseconds();
		if(now<previous||now-previous>10000)
			__atomic_store_n(&race->failed,true,__ATOMIC_RELEASE);
		previous=now;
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
		task_yield();
	}
	return 0;
}

static bool time_advances(void){
	uint64_t before=timer_read_milliseconds();
	for(uint64_t i=0;i<1000000;i++)
		if(timer_read_milliseconds()>before)return true;
	return false;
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
	{
		clocksource source={
		.name="clocksource-32-wrap",.read=fake_read,
			.frequency=1000000000,.rating=UINT32_MAX,.mask_bits=32,
		};
		clocksource_read_race race={0};
		task*reader;
		uint64_t before=timer_read_milliseconds(),base=0,fake_ms=0;
		int failed=0,joined;
		bool registered=false;
		reader=task_create_kernel_ex("clocksource-read-race",
			clocksource_read_worker,&race,TASK_PRIORITY_DEFAULT,false);
		if(!reader)return ENOMEM;
		if(task_start(reader)){
			task_free(reader);
			return EIO;
		}
		while(!__atomic_load_n(&race.started,__ATOMIC_ACQUIRE))
			task_yield();
		task_msleep(1);
		__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
		if(clocksource_register(&source))failed=1;
		else{
			registered=true;
			if(clocksource_get_current()!=&source)failed=1;
			base=clocksource_elapsed();
			__atomic_store_n(&fake_raw,0xffffffff,__ATOMIC_RELAXED);
			if(clocksource_elapsed()!=base+0xfffffffe)failed=1;
			__atomic_store_n(&fake_raw,1,__ATOMIC_RELAXED);
			if(clocksource_elapsed()!=base+0x100000000)failed=1;
			fake_ms=timer_read_milliseconds();
			if(fake_ms<before||fake_ms-before>5000)failed=1;
			if(clocksource_unregister(&source))failed=1;
			else registered=false;
			if(clocksource_get_current()!=source_before_fake)failed=1;
			uint64_t restored=timer_read_milliseconds();
			if(restored<fake_ms||restored-before>10000)failed=1;
		}
		if(registered&&clocksource_unregister(&source))failed=1;
		__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
		joined=task_join(reader,NULL);
		if(failed||joined||__atomic_load_n(&race.failed,__ATOMIC_ACQUIRE))
			return EIO;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(clocksource_wrap,"clocksource",
	"clocksource wraparound self test",run,SELFTEST_DEFAULT);
