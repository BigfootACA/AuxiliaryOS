/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "x86-rtc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<time.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/rtc.h>
#include<kernel/time/timer.h>

static int x86_rtc_realtime_selftest(void){
	timespec rtc_time,realtime;
	int64_t delta;
	int r;
	if((r=rtc_read_time(&rtc_time))!=0)return r;
	if((r=kernel_clock_gettime(CLOCK_REALTIME,&realtime))!=0)return r;
	delta=realtime.tv_sec-rtc_time.tv_sec;
	if(delta<-2||delta>2){
		log_error("FAIL: CLOCK_REALTIME differs from CMOS RTC by %lld seconds",
			(long long)delta);
		return EIO;
	}
	log_debug("x86 RTC realtime self test passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(x86_rtc,"x86-rtc",
	"CLOCK_REALTIME matches the CMOS RTC after task init",
	x86_rtc_realtime_selftest,SELFTEST_DEFAULT);
