/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "realtime-clock-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<stdio.h>
#include<sys/timex.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/time/rtc.h>
#include<kernel/time/timer.h>
#include"../../task/syscall_time/syscall-time-private.h"

#define TEST_RTC_EPOCH INT64_C(1800000000)
#define TEST_PHASE_NS INT64_C(1000000)
#define TEST_PHASE_US (TEST_PHASE_NS/INT64_C(1000))
#define TEST_RTC_WINDOW INT64_C(2)

typedef struct realtime_test_state{
	device*host;
	bool host_removed;
	device parent_dev;
	driver parent_driver;
	device test_dev;
	device replacement_dev;
	timespec rtc_time;
	int rtc_result;
	unsigned passed,failed;
}realtime_test_state;

typedef struct rtc_setter_race{
	completion first_entered,second_entered,first_release,second_release;
	completion first_started,second_started,first_done,second_done;
	int first_result,second_result;
	timespec first_time,second_time;
}rtc_setter_race;

typedef struct rtc_setter_work{
	rtc_setter_race*race;
	bool first;
}rtc_setter_work;

static realtime_test_state state;

static void check(bool ok,const char*what){
	if(ok)state.passed++;
	else{
		state.failed++;
		log_error("FAIL: %s",what);
	}
}

static int test_read_time(device*dev,timespec*time){
	(void)dev;
	if(state.rtc_result)return state.rtc_result;
	*time=state.rtc_time;
	return 0;
}

static int test_set_time(device*dev,const timespec*time){
	(void)dev;
	state.rtc_time=*time;
	return 0;
}

static const rtc_ops test_rtc_ops={
	.read_time=test_read_time,.set_time=test_set_time,
};

static int test_rtc_register(void){
	return rtc_register_ops(&state.test_dev,&test_rtc_ops);
}

static bool test_within(timespec*value,int64_t epoch);

static bool rtc_sysfs_path(char*out,size_t size,const char*name){
	char entry[64],path[128],text[96],expected[96];
	file*directory=NULL;
	if(snprintf(expected,sizeof(expected),"%s\n",name)>=(int)sizeof(expected))
		return false;
	if(file_open(NULL,&directory,"/sys/class/rtc",FILE_READ|FILE_DIR))
		return false;
	for(size_t index=0;;index++){
		file*fo=NULL;
		size_t done=0;
		if(file_readdir(directory,index,entry,sizeof(entry)))break;
		if(strncmp(entry,"rtc",3))continue;
		if(snprintf(path,sizeof(path),"/sys/class/rtc/%s/name",entry)>=
			(int)sizeof(path)){file_unref(directory);return false;}
		if(file_open(NULL,&fo,path,FILE_READ))continue;
		if(file_read(fo,text,sizeof(text)-1,&done)){file_unref(fo);continue;}
		file_unref(fo);
		text[done]=0;
		if(strcmp(text,expected))continue;
		file_unref(directory);
		return snprintf(out,size,"/sys/class/rtc/%s",entry)<(int)size;
	}
	file_unref(directory);
	return false;
}

static bool rtc_sysfs_text(const char*base,const char*name,const char*expected){
	char path[128],text[96];
	file*fo=NULL;
	size_t done=0;
	if(snprintf(path,sizeof(path),"%s/%s",base,name)>=(int)sizeof(path))return false;
	if(file_open(NULL,&fo,path,FILE_READ))return false;
	if(file_read(fo,text,sizeof(text)-1,&done)){file_unref(fo);return false;}
	file_unref(fo);
	text[done]=0;
	return !strcmp(text,expected);
}

/* Every case starts from a clock without an anchor and without a provider. */
static void test_fixture_reset(void){
	if(rtc_device_get()==&state.test_dev)(void)rtc_unregister(&state.test_dev);
	if(rtc_device_get()==&state.replacement_dev)
		(void)rtc_unregister(&state.replacement_dev);
	state.rtc_result=0;
	state.rtc_time=(timespec){.tv_sec=TEST_RTC_EPOCH};
	rtc_test_set_register_resync_hook(NULL,NULL);
	rtc_test_set_time_publish_hook(NULL,NULL);
	syscall_time_test_set_ensure_hook(NULL,NULL);
	syscall_time_test_set_read_hook(NULL,NULL);
	syscall_time_test_clear_state();
}

static void test_register_set_time_hook(void*arg){
	const timespec*value=arg;
	rtc_test_set_register_resync_hook(NULL,NULL);
	check(rtc_set_time(value)==0,
		"set RTC time after provider publication and before realtime resync");
}

static void test_register_set_time_race(void){
	timespec updated={.tv_sec=TEST_RTC_EPOCH+1000};
	timespec result;
	check(syscall_time_read(&result)==0,
		"anchor fallback realtime before RTC set-time interleaving");
	rtc_test_set_register_resync_hook(test_register_set_time_hook,
		(void*)&updated);
	check(test_rtc_register()==0,
		"register RTC while sysfs since_epoch updates it");
	check(rtc_read_time(&result)==0&&test_within(&result,updated.tv_sec),
		"RTC set-time updates the provider's base and tick");
	check(syscall_time_read(&result)==0,
		"read realtime after the RTC set-time interleaving");
	check(test_within(&result,updated.tv_sec),
		"the concurrent RTC set-time anchors fallback realtime");
}

static void test_register_set_time_user_race(void){
	const timespec user_time={.tv_sec=TEST_RTC_EPOCH+10};
	timespec updated={.tv_sec=TEST_RTC_EPOCH+1000};
	timespec result;
	check(syscall_time_set(&user_time)==0,
		"set user realtime before the concurrent RTC update");
	rtc_test_set_register_resync_hook(test_register_set_time_hook,
		(void*)&updated);
	check(test_rtc_register()==0,
		"register RTC while a user-set clock races its set-time update");
	check(rtc_read_time(&result)==0&&test_within(&result,updated.tv_sec),
		"the concurrent set-time updates the RTC provider");
	check(syscall_time_read(&result)==0,
		"read user realtime after the concurrent RTC update");
	check(test_within(&result,user_time.tv_sec),
		"a concurrent RTC set-time preserves user realtime");
}

static void test_rtc_set_time_publish_hook(const timespec*value,void*arg){
	rtc_setter_race*race=arg;
	bool first=value->tv_sec==race->first_time.tv_sec;
	if(first){
		complete(&race->first_entered);
		(void)wait_for_completion(&race->first_release);
	}else{
		complete(&race->second_entered);
		(void)wait_for_completion(&race->second_release);
	}
}

static int test_rtc_setter_worker(void*arg){
	rtc_setter_work*work=arg;
	rtc_setter_race*race=work->race;
	completion*started=work->first?&race->first_started:&race->second_started;
	completion*done=work->first?&race->first_done:&race->second_done;
	int*result=work->first?&race->first_result:&race->second_result;
	timespec*time=work->first?&race->first_time:&race->second_time;
	complete(started);
	*result=rtc_set_time(time);
	complete(done);
	return *result;
}

static void test_concurrent_rtc_setters(void){
	rtc_setter_race race={0};
	rtc_setter_work first={.race=&race,.first=true};
	rtc_setter_work second={.race=&race,.first=false};
	task*first_task=NULL,*second_task=NULL;
	timespec cached;
	int first_code=EIO,second_code=EIO;
	bool overlapped=false;
	race.first_time=(timespec){.tv_sec=TEST_RTC_EPOCH+3000};
	race.second_time=(timespec){.tv_sec=TEST_RTC_EPOCH+4000};
	completion_init(&race.first_entered,"rtc-set-first-entered");
	completion_init(&race.second_entered,"rtc-set-second-entered");
	completion_init(&race.first_release,"rtc-set-first-release");
	completion_init(&race.second_release,"rtc-set-second-release");
	completion_init(&race.first_started,"rtc-set-first-started");
	completion_init(&race.second_started,"rtc-set-second-started");
	completion_init(&race.first_done,"rtc-set-first-done");
	completion_init(&race.second_done,"rtc-set-second-done");
	check(syscall_time_read(&cached)==0,
		"anchor fallback realtime before concurrent RTC setters");
	state.rtc_result=ENODATA;
	check(test_rtc_register()==0,
		"register RTC with no initial time before concurrent setters");
	state.rtc_result=0;
	rtc_test_set_time_publish_hook(test_rtc_set_time_publish_hook,&race);
	first_task=task_create_kernel_ex("rtc-set-first",test_rtc_setter_worker,
		&first,TASK_PRIORITY_DEFAULT,false);
	check(first_task!=NULL,"create first RTC setter task");
	if(!first_task)goto out;
	check(task_start(first_task)==0,"start first RTC setter task");
	check(selftest_wait_completion(&race.first_entered)==0,
		"first RTC setter pauses after hardware readback");
	second_task=task_create_kernel_ex("rtc-set-second",test_rtc_setter_worker,
		&second,TASK_PRIORITY_DEFAULT,false);
	check(second_task!=NULL,"create second RTC setter task");
	if(!second_task)goto release_first;
	check(task_start(second_task)==0,"start second RTC setter task");
	check(selftest_wait_completion(&race.second_started)==0,
		"second RTC setter begins while first is paused");
	overlapped=wait_for_completion_timeout(&race.second_entered,20)==0;
	check(!overlapped,
		"second setter waits for the first set/read/cache transaction");
release_first:
	complete(&race.first_release);
	if(first_task){
		check(selftest_wait_completion(&race.first_done)==0,
			"first RTC setter publishes before the second transaction");
		check(task_join(first_task,&first_code)==0,
			"join first RTC setter task");
		first_task=NULL;
	}
	if(second_task){
		if(!overlapped)
			check(selftest_wait_completion(&race.second_entered)==0,
				"second RTC setter reaches readback after first publishes");
		complete(&race.second_release);
		check(selftest_wait_completion(&race.second_done)==0,
			"second RTC setter publishes its hardware time");
		check(task_join(second_task,&second_code)==0,
			"join second RTC setter task");
		second_task=NULL;
	}
	check(race.first_result==0&&first_code==0&&
		race.second_result==0&&second_code==0,
		"both serialized RTC setters report successful completion");
	check(state.rtc_time.tv_sec==race.second_time.tv_sec,
		"hardware retains the last serialized RTC setter value");
	check(rtc_read_time(&cached)==0&&
		cached.tv_sec==race.second_time.tv_sec,
		"RTC framework cache matches the last successful hardware set");
	check(syscall_time_read(&cached)==0&&
		test_within(&cached,race.first_time.tv_sec),
		"fallback realtime was handed off by the first successful setter");
out:
	rtc_test_set_time_publish_hook(NULL,NULL);
	if(first_task){
		complete(&race.first_release);
		(void)task_join(first_task,NULL);
	}
	if(second_task){
		complete(&race.second_release);
		(void)task_join(second_task,NULL);
	}
	if(rtc_device_get()==&state.test_dev)(void)rtc_unregister(&state.test_dev);
}

static void test_ntp_time_adjustment_preserves_late_rtc(bool single_shot){
	const int64_t requested_us=INT64_C(300000);
	time_discipline_request request={0};
	timespec before,after;
	uint64_t start,freq;
	request.modes=single_shot?ADJ_OFFSET_SINGLESHOT:ADJ_OFFSET|ADJ_NANO;
	request.offset=single_shot?requested_us:requested_us*INT64_C(1000);
	check(syscall_time_read(&before)==0,
		"anchor fallback before an NTP adjustment");
	check(syscall_time_adjust(&request)>=0,
		single_shot?"start an NTP single-shot offset":"start an NTP offset");
	freq=timer_read_freq();
	start=timer_read_tick();
	while(freq&&timer_read_tick()-start<freq/10U)task_yield();
	memzero(&request,sizeof(request));
	request.modes=ADJ_OFFSET_SS_READ;
	check(syscall_time_adjust(&request)>=0&&request.offset>0&&
		request.offset<requested_us,
		"partially apply the NTP correction before late RTC registration");
	check(test_rtc_register()==0,
		"register a valid RTC while NTP phase remains pending");
	check(syscall_time_read(&after)==0&&after.tv_sec<TEST_RTC_WINDOW,
		"late RTC registration does not replace NTP-adjusted fallback time");
	memzero(&request,sizeof(request));
	request.modes=ADJ_OFFSET_SS_READ;
	check(syscall_time_adjust(&request)>=0&&request.offset>0&&
		request.offset<requested_us,
		"late RTC registration preserves the remaining NTP phase");
	check(!rtc_unregister(&state.test_dev),
		"unregister RTC after the NTP handoff check");
}

static void test_register_unregister_hook(void*arg){
	(void)arg;
	rtc_test_set_register_resync_hook(NULL,NULL);
	check(rtc_unregister(&state.test_dev)==0,
		"unregister RTC after publication and before realtime resync");
}

static void test_register_unregister_race(void){
	timespec result;
	check(syscall_time_read(&result)==0,
		"anchor fallback realtime before RTC unregister interleaving");
	rtc_test_set_register_resync_hook(test_register_unregister_hook,NULL);
	check(test_rtc_register()==0,
		"register RTC while unregister races its realtime handoff");
	check(!rtc_device_get(),
		"the interleaved unregister leaves no RTC provider");
	check(syscall_time_read(&result)==0,
		"read realtime after the RTC unregister interleaving");
	check(result.tv_sec<TEST_RTC_WINDOW,
		"an unregistered RTC cannot anchor realtime after unregister");
}

static void test_register_replace_hook(void*arg){
	(void)arg;
	rtc_test_set_register_resync_hook(NULL,NULL);
	check(rtc_unregister(&state.test_dev)==0,
		"unregister old RTC before registering its replacement");
	state.rtc_result=ENODATA;
	check(rtc_register_ops(&state.replacement_dev,&test_rtc_ops)==0,
		"register an unreadable replacement before old realtime resync");
	state.rtc_result=0;
}

static void test_register_replacement_race(void){
	timespec result;
	memset(&state.replacement_dev,0,sizeof(state.replacement_dev));
	strlcpy(state.replacement_dev.id,"realtime-clock-replacement",
		sizeof(state.replacement_dev.id));
	check(syscall_time_read(&result)==0,
		"anchor fallback realtime before RTC replacement interleaving");
	rtc_test_set_register_resync_hook(test_register_replace_hook,NULL);
	check(test_rtc_register()==0,
		"register old RTC while a replacement races its realtime handoff");
	check(rtc_device_get()==&state.replacement_dev,
		"the replacement remains the active RTC provider");
	check(syscall_time_read(&result)==0,
		"read realtime after the RTC replacement interleaving");
	check(result.tv_sec<TEST_RTC_WINDOW,
		"an old RTC registration cannot anchor after replacement");
}

static void test_register_valid_replace_hook(void*arg){
	const timespec*replacement_time=arg;
	rtc_test_set_register_resync_hook(NULL,NULL);
	check(rtc_unregister(&state.test_dev)==0,
		"unregister old RTC before registering a valid replacement");
	memset(&state.replacement_dev,0,sizeof(state.replacement_dev));
	strlcpy(state.replacement_dev.id,"realtime-clock-valid-replacement",
		sizeof(state.replacement_dev.id));
	state.rtc_time=*replacement_time;
	check(rtc_register_ops(&state.replacement_dev,&test_rtc_ops)==0,
		"register a valid replacement before the old realtime handoff");
}

static void test_register_valid_replacement_race(void){
	timespec replacement={.tv_sec=TEST_RTC_EPOCH+2000};
	timespec result;
	check(syscall_time_read(&result)==0,
		"anchor fallback realtime before valid RTC replacement");
	rtc_test_set_register_resync_hook(test_register_valid_replace_hook,
		&replacement);
	check(test_rtc_register()==0,
		"register old RTC while a valid replacement races its handoff");
	check(rtc_device_get()==&state.replacement_dev,
		"the valid replacement remains the active RTC provider");
	check(syscall_time_read(&result)==0,
		"read realtime after the valid replacement interleaving");
	check(test_within(&result,replacement.tv_sec),
		"the valid replacement applies its own realtime resync");
}

static bool test_within(timespec*value,int64_t epoch){
	return value->tv_sec>=epoch&&value->tv_sec<epoch+TEST_RTC_WINDOW;
}

static void test_user_epoch_survives(void){
	timespec result;
	const timespec epoch={.tv_sec=0,.tv_nsec=0};
	char base[96],path[128],text[96],*end;
	file*opened=NULL;
	size_t done=0;
	long long since_epoch;
	bool read_ok=false;
	check(syscall_time_set(&epoch)==0,
		"set CLOCK_REALTIME to the Unix epoch");
	state.rtc_time=epoch;
	check(test_rtc_register()==0,
		"register a late RTC after the explicit clock set");
	check(syscall_time_read(&result)==0,
		"read the realtime clock after the late registration");
	check(result.tv_sec>=0&&result.tv_sec<TEST_RTC_WINDOW,
		"a late RTC registration keeps the explicit epoch");
	check(rtc_sysfs_path(base,sizeof(base),"rtc-test-driver rtc-parent"),
		"find the Linux rtcN class directory");
	check(rtc_sysfs_text(base,"name","rtc-test-driver rtc-parent\n"),
		"RTC name uses the Linux class format");
	check(rtc_sysfs_text(base,"date","1970-01-01\n"),
		"RTC date uses YYYY-MM-DD");
	check(rtc_sysfs_text(base,"time","00:00:00\n"),
		"RTC time uses 24-hour hh:mm:ss");
	check(rtc_sysfs_text(base,"hctosys","0\n"),
		"RTC hctosys stays clear after a user-set clock");
	check(rtc_sysfs_text(base,"max_user_freq","64\n"),
		"RTC publishes Linux max_user_freq");
	if(snprintf(path,sizeof(path),"%s/max_user_freq",base)<(int)sizeof(path)){
		check(file_open(NULL,&opened,path,FILE_READ|FILE_WRITE)==0&&opened,
			"RTC max_user_freq is writable");
		if(opened){
			check(!file_write(opened,"128\n",4,&done),
				"RTC max_user_freq accepts a Linux value");
			file_unref(opened),opened=NULL;
		}
		check(rtc_sysfs_text(base,"max_user_freq","128\n"),
			"RTC max_user_freq reports a written value");
		check(!file_open(NULL,&opened,path,FILE_READ|FILE_WRITE),
			"reopen RTC max_user_freq for range checks");
		if(opened){
			check(file_write(opened,"0\n",2,&done)==EINVAL,
				"RTC max_user_freq rejects zero");
			check(file_write(opened,"4096\n",5,&done)==EINVAL,
				"RTC max_user_freq rejects values above 4095");
			check(file_write(opened,"18446744073709551616\n",
				sizeof("18446744073709551616\n")-1,&done)==ERANGE,
				"RTC max_user_freq reports Linux overflow");
			file_unref(opened),opened=NULL;
		}
		check(rtc_sysfs_text(base,"max_user_freq","128\n"),
			"RTC max_user_freq keeps its value after invalid writes");
	}
	if(snprintf(path,sizeof(path),"%s/since_epoch",base)<(int)sizeof(path)&&
		!file_open(NULL,&opened,path,FILE_READ)){
		if(!file_read(opened,text,sizeof(text)-1,&done)){
			read_ok=true;
			check(true,"read RTC since_epoch");
			if(done<sizeof(text))text[done]=0;
		}else check(false,"read RTC since_epoch");
		file_unref(opened),opened=NULL;
		if(read_ok&&done<sizeof(text)){
			end=NULL;
			since_epoch=strtoll(text,&end,10);
			while(end&&*end=='\n')end++;
			check(since_epoch==0&&end&&!*end,
				"RTC since_epoch is a decimal epoch value");
		}
	}
	check(snprintf(path,sizeof(path),"%s/since_epoch",base)<(int)sizeof(path)&&
		file_open(NULL,&opened,path,FILE_READ|FILE_WRITE)==EACCES&&!opened,
		"RTC since_epoch is read-only");
	check(!rtc_unregister(&state.test_dev),
		"unregister the late RTC");
}

static void test_hctosys_survives_user_set(void){
	char base[96];
	const timespec updated={.tv_sec=TEST_RTC_EPOCH+10};
	state.rtc_time=(timespec){.tv_sec=TEST_RTC_EPOCH};
	check(test_rtc_register()==0,
		"register the RTC that owns the initial system clock");
	check(rtc_sysfs_path(base,sizeof(base),"rtc-test-driver rtc-parent"),
		"find the boot-owning RTC class directory");
	check(rtc_sysfs_text(base,"hctosys","1\n"),
		"the boot-owning RTC reports hctosys");
	check(syscall_time_set(&updated)==0,
		"set the system clock and write it back to the boot-owning RTC");
	check(rtc_sysfs_text(base,"hctosys","1\n"),
		"a user clock set does not clear the RTC hctosys marker");
	check(!rtc_unregister(&state.test_dev),
		"unregister the boot-owning RTC");
}

static void test_enodata_keeps_phase(void){
	time_discipline_request request;
	timespec result;
	check(syscall_time_read(&result)==0,
		"anchor the realtime clock before an RTC appears");
	memset(&request,0,sizeof(request));
	request.modes=ADJ_OFFSET|ADJ_NANO;
	request.offset=TEST_PHASE_NS;
	check(syscall_time_adjust(&request)>=0,
		"start an ADJ_OFFSET correction");
	state.rtc_result=ENODATA;
	check(test_rtc_register()==0,
		"register an RTC without a valid reading");
	memset(&request,0,sizeof(request));
	request.modes=ADJ_OFFSET_SS_READ;
	check(syscall_time_adjust(&request)>=0&&
		request.offset>TEST_PHASE_US/2&&request.offset<=TEST_PHASE_US,
		"an RTC without a valid reading keeps the correction");
	check(!rtc_unregister(&state.test_dev),
		"unregister the RTC without a valid reading");
}

static void test_invalid_rtc_value(void){
	state.rtc_time=(timespec){.tv_sec=-1};
	check(test_rtc_register()==EINVAL,
		"reject an RTC second below the epoch");
	state.rtc_time=(timespec){.tv_sec=TEST_RTC_EPOCH,
		.tv_nsec=INT64_C(1000000000)};
	check(test_rtc_register()==EINVAL,
		"reject an RTC nanosecond outside the second");
	check(!rtc_device_get(),
		"a rejected RTC leaves no provider behind");
}

static void test_out_of_range_seconds(void){
	timespec result;
	const timespec at_limit={.tv_sec=SYSCALL_TIME_SETTOD_SEC_MAX};
	const timespec beyond={.tv_sec=INT64_MAX};
	state.rtc_time=at_limit;
	check(test_rtc_register()==EINVAL,
		"reject an RTC second at the settimeofday limit");
	(void)rtc_unregister(&state.test_dev);
	state.rtc_time=beyond;
	check(test_rtc_register()==EINVAL,
		"reject an RTC second beyond the settimeofday limit");
	(void)rtc_unregister(&state.test_dev);
	check(!rtc_device_get(),
		"an out-of-range RTC leaves no provider behind");
	syscall_time_resync(&beyond,0);
	check(syscall_time_read(&result)==0,
		"read the clock after the rejected resync");
	check(result.tv_sec>=0&&result.tv_sec<TEST_RTC_WINDOW,
		"a rejected resync leaves the clock at the fallback epoch");
	check(syscall_time_set(&at_limit)==EINVAL,
		"reject a clock set at the settimeofday limit");
	check(syscall_time_set(&beyond)==EINVAL,
		"reject a clock set beyond the settimeofday limit");
	check(syscall_time_read(&result)==0,
		"read the clock after the rejected sets");
	check(result.tv_sec>=0&&result.tv_sec<TEST_RTC_WINDOW,
		"a rejected clock set leaves the clock at the fallback epoch");
}

static void test_ensure_hook(void*arg){
	(void)arg;
	check(test_rtc_register()==0,
		"register the RTC while the clock anchors its fallback");
}

static void test_ensure_registration_race(void){
	timespec result;
	syscall_time_test_set_ensure_hook(test_ensure_hook,NULL);
	check(syscall_time_read(&result)==0,
		"read the clock while the RTC registers");
	check(test_within(&result,TEST_RTC_EPOCH),
		"the interleaved registration anchors the RTC value");
}

static void test_read_hook(void*arg){
	const timespec*value=arg;
	syscall_time_resync(value,0);
}

static void test_anchor_update_no_underflow(void){
	timespec sampled;
	timespec rtc_value={.tv_sec=TEST_RTC_EPOCH};
	check(syscall_time_read(&sampled)==0,
		"anchor the fallback clock before the resync");
	syscall_time_test_set_read_hook(test_read_hook,&rtc_value);
	check(syscall_time_read(&sampled)==0,
		"read the clock after the anchor was replaced");
	check(test_within(&sampled,TEST_RTC_EPOCH),
		"the replaced anchor does not underflow the tick sample");
}

static void test_set_hook(void*arg){
	(void)arg;
	check(syscall_time_set(
		&(timespec){.tv_sec=TEST_RTC_EPOCH}
	)==0,"set an explicit time while the clock reads");
}

static void test_set_sampling_order(void){
	timespec result;
	check(syscall_time_read(&result)==0,
		"anchor the fallback clock before the explicit set");
	syscall_time_test_set_read_hook(test_set_hook,NULL);
	check(syscall_time_read(&result)==0,
		"read the clock after an explicit set replaced the anchor");
	check(test_within(&result,TEST_RTC_EPOCH),
		"the explicit set does not underflow the tick sample");
}

static void test_resync_notifies_timerfd(void){
	timespec result;
	timespec rtc_value={.tv_sec=TEST_RTC_EPOCH};
	uint64_t before=timerfd_test_clock_generation();
	check(syscall_time_read(&result)==0,
		"anchor the fallback clock before the RTC resync");
	check(timerfd_test_clock_generation()==before,
		"anchoring the fallback clock does not notify timerfds");
	syscall_time_resync(&rtc_value,0);
	check(timerfd_test_clock_generation()==before+1,
		"syscall_time_resync notifies waiting timerfds");
	syscall_time_resync(&rtc_value,0);
	check(timerfd_test_clock_generation()==before+1,
		"a no-op resync does not notify timerfds");
}

static int realtime_clock_selftest(void){
	state.passed=state.failed=0;
	memset(&state.parent_dev,0,sizeof(state.parent_dev));
	memset(&state.parent_driver,0,sizeof(state.parent_driver));
	memset(&state.test_dev,0,sizeof(state.test_dev));
	strlcpy(state.parent_dev.id,"rtc-parent",sizeof(state.parent_dev.id));
	strlcpy(state.parent_driver.id,"rtc-test-driver",sizeof(state.parent_driver.id));
	strlcpy(state.parent_driver.name,"rtc-test-driver",sizeof(state.parent_driver.name));
	state.parent_dev.driver=&state.parent_driver;
	strlcpy(state.test_dev.id,"realtime-clock-selftest",
		sizeof(state.test_dev.id));
	state.test_dev.parent=&state.parent_dev;
	state.replacement_dev.parent=&state.parent_dev;
	syscall_time_test_state_save();
	state.host=device_find_by_driver_id("arm-pl031");
	if(state.host&&driver_call_remove(state.host)==0)state.host_removed=true;
	check(!rtc_device_get(),"detach the host RTC provider");
	check(timer_read_freq()>0,"the timer counter is initialized");
	test_fixture_reset();
	test_hctosys_survives_user_set();
	test_fixture_reset();
	test_user_epoch_survives();
	test_fixture_reset();
	test_enodata_keeps_phase();
	test_fixture_reset();
	test_invalid_rtc_value();
	test_fixture_reset();
	test_out_of_range_seconds();
	test_fixture_reset();
	test_ensure_registration_race();
	test_fixture_reset();
	test_register_set_time_race();
	test_fixture_reset();
	test_register_set_time_user_race();
	test_fixture_reset();
	test_concurrent_rtc_setters();
	test_fixture_reset();
	test_ntp_time_adjustment_preserves_late_rtc(false);
	test_fixture_reset();
	test_ntp_time_adjustment_preserves_late_rtc(true);
	test_fixture_reset();
	test_register_unregister_race();
	test_fixture_reset();
	test_register_replacement_race();
	test_fixture_reset();
	test_register_valid_replacement_race();
	test_fixture_reset();
	test_anchor_update_no_underflow();
	test_fixture_reset();
	test_set_sampling_order();
	test_fixture_reset();
	test_resync_notifies_timerfd();
	test_fixture_reset();
	syscall_time_test_state_restore();
	if(state.host_removed){
		check(driver_call_probe(state.host)==0,
			"restore the host RTC provider");
		state.host_removed=false;
	}
	log_info("realtime clock self test done: %u passed, %u failed",
		state.passed,state.failed);
	return state.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(realtime_clock,"realtime-clock",
	"late RTC realtime anchoring races",realtime_clock_selftest,
	SELFTEST_DEFAULT);
