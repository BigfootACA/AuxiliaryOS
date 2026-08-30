/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-seat-axis-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/seat-private.h"

static unsigned window_seat_axis_failures;

static void window_seat_axis_check(bool valid,const char*message){
	if(valid)return;
	window_seat_axis_failures++;
	log_error("FAIL: %s",message);
}

static int window_seat_axis_selftest(void){
	window_seat_axis axis={0};
	input_event_data legacy={.type=EV_REL,.code=REL_WHEEL,.value=-1};
	input_event_data high_resolution={.type=EV_REL,.code=REL_WHEEL_HI_RES,.value=-60};
	input_event_data resolved={0};
	int64_t value=0;

	window_seat_axis_failures=0;
	window_seat_axis_accumulate(&axis,&legacy);
	window_seat_axis_check(
		window_seat_axis_resolve(&axis,&value,&resolved)&&
		value==-1&&resolved.code==REL_WHEEL,
		"legacy wheel data is retained when no high-resolution axis is present"
	);
	window_seat_axis_accumulate(&axis,&high_resolution);
	window_seat_axis_accumulate(&axis,&high_resolution);
	window_seat_axis_check(
		window_seat_axis_resolve(&axis,&value,&resolved)&&
		value==-120&&resolved.code==REL_WHEEL_HI_RES,
		"high-resolution wheel data replaces the legacy approximation"
	);
	window_seat_axis_reset(&axis);
	window_seat_axis_check(
		!window_seat_axis_resolve(&axis,&value,&resolved)&&value==0,
		"axis reset removes the complete synchronized frame"
	);
	window_seat_axis_accumulate(&axis,&legacy);
	high_resolution.value=60;
	window_seat_axis_accumulate(&axis,&high_resolution);
	high_resolution.value=-60;
	window_seat_axis_accumulate(&axis,&high_resolution);
	window_seat_axis_check(
		!window_seat_axis_resolve(&axis,&value,&resolved)&&
		value==0&&resolved.code==REL_WHEEL_HI_RES,
		"a zero high-resolution net movement does not fall back to a legacy detent"
	);
	return window_seat_axis_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_seat_axis,"window-seat-axis","window seat pointer-axis self test",
	window_seat_axis_selftest,SELFTEST_DEFAULT
);
