/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "thermal-step-test"
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../drivers/thermal/core/thermal-core.h"

static unsigned passed,failed,state;
static int read_error;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static int step_get_max(thermal_cooling_device*cooling,unsigned*value){
	(void)cooling;
	*value=4;
	return 0;
}

static int step_get_cur(thermal_cooling_device*cooling,unsigned*value){
	(void)cooling;
	*value=state;
	return read_error;
}

static int step_set_cur(thermal_cooling_device*cooling,unsigned value){
	(void)cooling;
	state=value;
	return 0;
}

static const thermal_cooling_device_ops step_ops={
	.get_max_state=step_get_max,
	.get_cur_state=step_get_cur,
	.set_cur_state=step_set_cur,
};

static thermal_cooling_device cooling={
	.name="step-test",.ops=&step_ops,.registered=true,.lock=mutex_initiator("step-test"),
};

/* A zone inside its retry window: it is not read, so it needs no sensor. */
static void unread_zone(void){
	thermal_map map={.cooling=&cooling};
	thermal_zone zone={
		.name="step-unread",.native_sensor=(struct sensor_channel*)&map,
		.maps=&map,.map_count=1,.read_error_reported=true,
		.retry_at=timer_read_milliseconds()+60000,
	};
	(void)thermal_update_zone(&zone);
}

/* What a zone that was read leaves behind. */
static void read_zone(unsigned target){
	cooling.governor_mapped=true;
	cooling.governor_valid=true;
	cooling.governor_target=MAX(cooling.governor_target,target);
}

static unsigned step(unsigned delay){
	return thermal_cooling_step(&cooling,delay);
}

static int thermal_step_test(void){
	passed=failed=0;
	read_error=0;
	cooling.policy_valid=false;

	state=0;
	thermal_cooling_begin(&cooling);
	unread_zone();
	read_zone(1);
	(void)step(100);
	check(state==1,"an unread zone does not stop another from raising the state");

	state=0;
	cooling.policy_valid=true;
	cooling.policy_vote=2;
	thermal_cooling_begin(&cooling);
	unread_zone();
	(void)step(100);
	check(state==2,"an unread zone does not stop a policy vote");
	cooling.policy_valid=false;

	state=3;
	thermal_cooling_begin(&cooling);
	read_zone(0);
	unread_zone();
	(void)step(100);
	check(state==3,"the state is not lowered while a zone is unread");

	state=2;
	thermal_cooling_begin(&cooling);
	read_zone(0);
	check(step(UINT_MAX)==THERMAL_POLL_DEFAULT_MS&&state==1,"a step down is followed by another look");

	thermal_cooling_begin(&cooling);
	read_zone(2);
	check(step(UINT_MAX)==THERMAL_POLL_DEFAULT_MS&&state==2,"a step up is followed by another look");

	thermal_cooling_begin(&cooling);
	read_zone(2);
	check(step(UINT_MAX)==UINT_MAX&&state==2,"a state that holds needs no timer");

	read_error=EIO;
	state=0;
	thermal_cooling_begin(&cooling);
	read_zone(1);
	(void)step(100);
	check(!state,"a device whose state cannot be read is left alone");
	read_error=0;

	log_info("thermal step self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(thermal_step,"thermal-step","thermal cooling steps",thermal_step_test,SELFTEST_DEFAULT);
