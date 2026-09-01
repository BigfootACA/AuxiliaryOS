/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "hid-input-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/hid/hid.h"

static unsigned hid_input_failures;

static void hid_input_check(bool valid,const char*message){
	if(valid)return;
	hid_input_failures++;
	log_error("FAIL: %s",message);
}

static void hid_input_check_mapping(
	uint32_t hid,unsigned flags,unsigned type,unsigned code,const char*message
){
	hid_usage usage={.hid=hid,.type=EV_MAX,.code=KEY_MAX,.mapped=true};
	hid_input_check(
		hidinput_map_usage(&usage,flags)&&usage.mapped&&usage.type==type&&usage.code==code,
		message
	);
}

static int hid_input_selftest(void){
	hid_usage unknown={.hid=HID_UP_CONSUMER|0xffffU,.type=EV_KEY,.code=KEY_A,.mapped=true};
	hid_usage ninth_button={.hid=HID_UP_BUTTON|9U,.type=EV_KEY,.code=KEY_A,.mapped=true};

	hid_input_failures=0;
	hid_input_check_mapping(
		HID_CP_AC_PAN,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		EV_REL,REL_HWHEEL,"Consumer AC Pan maps to horizontal wheel motion"
	);
	hid_input_check_mapping(
		HID_GD_WHEEL,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		EV_REL,REL_WHEEL,"generic desktop Wheel remains vertical wheel motion"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|8U,HID_MAIN_ITEM_VARIABLE,
		EV_KEY,BTN_TASK,"HID Button 8 maps to the final standard mouse button"
	);
	hid_input_check(
		!hidinput_map_usage(&ninth_button,HID_MAIN_ITEM_VARIABLE)&&
		!ninth_button.mapped&&!ninth_button.type&&!ninth_button.code,
		"button usages beyond the named standard mouse range remain unmapped"
	);
	hid_input_check(
		!hidinput_map_usage(&unknown,HID_MAIN_ITEM_VARIABLE)&&
		!unknown.mapped&&!unknown.type&&!unknown.code,
		"unknown Consumer usages clear stale mapping state"
	);
	return hid_input_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	hid_input,"hid-input","generic HID input usage mapping self test",
	hid_input_selftest,SELFTEST_DEFAULT
);
