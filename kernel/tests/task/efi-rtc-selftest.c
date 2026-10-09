/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-rtc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<limits.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/rtc.h>
#include<kernel/tests/selftest.h>
#include"../../uefi/execution/service-time.h"

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void conversion_tests(void){
	static const struct{
		efi_time calendar;
		int64_t seconds;
	}vectors[]={
		{{.year=1900,.month=1,.day=1,.timezone=0},INT64_C(-2208988800)},
		{{.year=1900,.month=1,.day=1,.timezone=-1440},INT64_C(-2209075200)},
		{{.year=1969,.month=12,.day=31,.hour=23,.minute=59,.second=59,.timezone=0},-1},
		{{.year=1970,.month=1,.day=1,.timezone=0},0},
		{{.year=1970,.month=1,.day=1,.hour=8,.timezone=-480},0},
		{{.year=1969,.month=12,.day=31,.hour=16,.timezone=480},0},
		{{.year=1970,.month=1,.day=1,.timezone=1440},86400},
		{{.year=1970,.month=1,.day=1,.timezone=-1440},-86400},
		{{.year=1970,.month=1,.day=1,.timezone=EFI_UNSPECIFIED_TIMEZONE},0},
		{{.year=2000,.month=2,.day=29,.timezone=0},INT64_C(951782400)},
		{{.year=2100,.month=3,.day=1,.timezone=0},INT64_C(4107542400)},
		{{.year=9999,.month=12,.day=31,.hour=23,.minute=59,.second=59,.timezone=0},INT64_C(253402300799)},
		{{.year=9999,.month=12,.day=31,.hour=23,.minute=59,.second=59,.timezone=1440},INT64_C(253402387199)},
	};
	static const efi_time invalid[]={
		{.year=1899,.month=12,.day=31},
		{.year=10000,.month=1,.day=1},
		{.year=2024,.month=0,.day=1},
		{.year=2024,.month=13,.day=1},
		{.year=2024,.month=1,.day=0},
		{.year=2024,.month=1,.day=32},
		{.year=1900,.month=2,.day=29},
		{.year=2100,.month=2,.day=29},
		{.year=2023,.month=2,.day=29},
		{.year=2024,.month=4,.day=31},
		{.year=2024,.month=1,.day=1,.hour=24},
		{.year=2024,.month=1,.day=1,.minute=60},
		{.year=2024,.month=1,.day=1,.second=60},
		{.year=2024,.month=1,.day=1,.nanosecond=1000000000},
		{.year=2024,.month=1,.day=1,.timezone=1441},
		{.year=2024,.month=1,.day=1,.timezone=-1441},
		{.year=2024,.month=1,.day=1,.daylight=0x80},
	};
	for(size_t i=0;i<ARRAY_SIZE(vectors);i++){
		timespec converted={0};
		efi_time input=vectors[i].calendar,actual={0};
		/* Daylight must not apply a second UTC offset. */
		input.daylight=EFI_TIME_ADJUST_DAYLIGHT|EFI_TIME_IN_DAYLIGHT;
		input.nanosecond=999999999;
		check(
			efi_time_to_timespec(&input,&converted)&&converted.tv_sec==vectors[i].seconds&&converted.tv_nsec==input.nanosecond,
			"calendar conversion follows the normative timezone sign without adjusting daylight twice"
		);
		check(
			efi_time_from_timespec(&converted,input.timezone,input.daylight,&actual)&&actual.year==input.year&&
			actual.month==input.month&&actual.day==input.day&&actual.hour==input.hour&&actual.minute==input.minute&&
			actual.second==input.second&&actual.nanosecond==input.nanosecond&&actual.timezone==input.timezone&&
			actual.daylight==input.daylight&&!actual.pad1&&!actual.pad2,
			"calendar roundtrip preserves date, subsecond and context at range boundaries"
		);
	}
	for(size_t i=0;i<ARRAY_SIZE(invalid);i++){
		timespec output={.tv_sec=42,.tv_nsec=17};
		check(!efi_time_to_timespec(&invalid[i],&output)&&output.tv_sec==42&&output.tv_nsec==17,"invalid EFI times preserve the output");
	}
	timespec edge={.tv_sec=0};
	efi_time output;
	check(!efi_time_to_timespec(NULL,&edge)&&!efi_time_to_timespec(&vectors[0].calendar,NULL),"calendar conversion rejects NULL");
	check(!efi_time_from_timespec(NULL,0,0,&output)&&!efi_time_from_timespec(&edge,0,0,NULL),"reverse conversion rejects NULL");
	edge.tv_sec=INT64_MAX;
	check(!efi_time_from_timespec(&edge,1440,0,&output),"reverse conversion bounds UTC before timezone arithmetic");
	edge.tv_sec=INT64_MIN;
	check(!efi_time_from_timespec(&edge,-1440,0,&output),"reverse conversion rejects negative overflow");
	edge=(timespec){.tv_sec=0,.tv_nsec=-1};
	check(!efi_time_from_timespec(&edge,0,0,&output),"reverse conversion rejects negative nanoseconds");
	edge.tv_nsec=1000000000;
	check(!efi_time_from_timespec(&edge,0,0,&output),"reverse conversion rejects a full nanosecond second");
	edge.tv_nsec=0;
	check(!efi_time_from_timespec(&edge,1441,0,&output)&&!efi_time_from_timespec(&edge,0,0x80,&output),"reverse conversion checks context");
	edge.tv_sec=INT64_C(-2208988801);
	check(!efi_time_from_timespec(&edge,0,0,&output),"reverse conversion rejects a local date before 1900");
	edge.tv_sec=INT64_C(253402300800);
	check(!efi_time_from_timespec(&edge,0,0,&output),"reverse conversion rejects a local date after 9999");
}

static int efi_rtc_selftest(void){
	passed=failed=0;
	conversion_tests();
	uint64_t before=rtc_alarm_events();
	task*child=user_task_create("efi-rtc-test","/efi/rtc.efi");
	check(child!=NULL,"create a native EFI RTC service fixture");
	if(child){
		task*pin=task_get(child);
		int code=-1;
		if(task_start(child)){
			check(false,"start the native EFI RTC service fixture");
			task_free(child);
		}else{
			check(!task_join(child,&code)&&code==0&&pin->image_status==EFI_SUCCESS,"native time and alarm services pass the scalar ABI regression");
			check(rtc_alarm_events()>before,"the programmed RTC alarm delivered a hardware interrupt");
		}
		task_put(pin);
	}
	log_info("EFI RTC self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_rtc,"efi-rtc","EFI RTC service self test",efi_rtc_selftest,SELFTEST_DEFAULT);
