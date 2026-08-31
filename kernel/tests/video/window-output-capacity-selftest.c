/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-output-capacity-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/device-private.h"

#define WINDOW_OUTPUT_CAPACITY_TEST_DEVICES 64U

static unsigned window_output_capacity_indices[WINDOW_OUTPUT_CAPACITY_TEST_DEVICES];
static unsigned window_output_capacity_reserved;
static unsigned window_output_capacity_failures;

static void window_output_capacity_check(bool valid,const char*message){
	if(valid)return;
	window_output_capacity_failures++;
	log_error("FAIL: %s",message);
}

static int window_output_capacity_selftest(void){
	window_output_capacity_failures=0;
	window_output_capacity_reserved=0;
	for(unsigned index=0;index<ARRAY_SIZE(window_output_capacity_indices);index++){
		unsigned output;
		if(window_device_registry_reserve(&output)!=0){
			window_output_capacity_check(false,"window output registry grows beyond its former 32-device limit");
			break;
		}
		for(unsigned previous=0;previous<window_output_capacity_reserved;previous++)
			window_output_capacity_check(window_output_capacity_indices[previous]!=output,"reserved output identifiers remain unique");
		window_output_capacity_indices[window_output_capacity_reserved++]=output;
	}
	window_output_capacity_check(
		window_output_capacity_reserved==ARRAY_SIZE(window_output_capacity_indices),
		"all dynamically tracked output slots reserve successfully"
	);
	while(window_output_capacity_reserved)
		window_device_registry_release(window_output_capacity_indices[--window_output_capacity_reserved]);
	return window_output_capacity_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_output_capacity,"window-output-capacity","window output registry dynamic capacity self test",
	window_output_capacity_selftest,SELFTEST_DEFAULT
);
