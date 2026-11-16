/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/wm-client.h>
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_STYLUS_MOTION,
		.window_id=41,
		.stylus={
			.timestamp_ms=1000,
			.sequence=7,
			.local_x=120,
			.local_y=80,
			.global_x=320,
			.global_y=180,
			.region=WINDOW_INPUT_REGION_CLIENT,
			.slot=3,
			.flags=WINDOW_STYLUS_TIP|WINDOW_STYLUS_IN_RANGE|
				WINDOW_STYLUS_ERASER|WINDOW_STYLUS_BARREL,
			.pressure=60000,
			.tilt_x=15000,
			.tilt_y=-9000,
			.source_kind=WINDOW_INPUT_SOURCE_TABLET,
			.target_frame=19,
			.seat_serial=88,
		},
	};
	check(sizeof(struct window_event_stylus)==96&&sizeof(struct window_event)==152,
		"stylus events keep the versioned 96-byte payload and current window ABI");
	check(WINDOW_EVENT_IS_STYLUS(event.type)&&!WINDOW_EVENT_IS_TOUCH(event.type),
		"stylus events are distinguishable from touch input");
	check(event.window_id==41&&event.stylus.local_x==120&&
		event.stylus.global_x==320&&event.stylus.pressure==60000&&
		event.stylus.tilt_x==15000&&event.stylus.tilt_y==-9000&&
		(event.stylus.flags&WINDOW_STYLUS_ERASER)&&
		(event.stylus.flags&WINDOW_STYLUS_BARREL),
		"applications receive coordinates, pressure, tilt and eraser state");
	event.type=WINDOW_EVENT_TOUCH_MOTION;
	check(WINDOW_EVENT_IS_TOUCH(event.type)&&!WINDOW_EVENT_IS_STYLUS(event.type),
		"touch input keeps its existing event range");
	if(failures){
		printf("ff-tablet-stylus: %u failure(s)\n",failures);
		return 1;
	}
	puts("ff-tablet-stylus: all checks passed");
	return 0;
}
