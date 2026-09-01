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
	uint32_t hid,unsigned flags,unsigned application,
	unsigned type,unsigned code,const char*message
){
	hid_usage usage={.hid=hid,.type=EV_MAX,.code=KEY_MAX,.mapped=true};
	hid_input_check(
		hidinput_map_usage(&usage,flags,application)&&usage.mapped&&usage.type==type&&usage.code==code,
		message
	);
}

static int hid_input_selftest(void){
	hid_usage unknown={.hid=HID_UP_CONSUMER|0xffffU,.type=EV_KEY,.code=KEY_A,.mapped=true};
	hid_usage ninth_button={.hid=HID_UP_BUTTON|9U,.type=EV_KEY,.code=KEY_A,.mapped=true};
	input_dev input={0};

	hid_input_failures=0;
	hid_input_check_mapping(
		HID_CP_AC_PAN,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		0,EV_REL,REL_HWHEEL,"Consumer AC Pan maps to horizontal wheel motion"
	);
	hid_input_check_mapping(
		HID_GD_WHEEL,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		0,EV_REL,REL_WHEEL,"generic desktop Wheel remains vertical wheel motion"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|8U,HID_MAIN_ITEM_VARIABLE,
		HID_GD_MOUSE,EV_KEY,BTN_TASK,"HID Button 8 maps to the final standard mouse button"
	);
	hid_input_check_mapping(
		HID_DG_TIPSWITCH,HID_MAIN_ITEM_VARIABLE,
		HID_DG_TOUCHSCREEN,EV_KEY,BTN_TOUCH,"digitizer Tip Switch maps to touch contact state"
	);
	hid_input_check_mapping(
		HID_DG_TIPPRESSURE,HID_MAIN_ITEM_VARIABLE,
		HID_DG_PEN,EV_ABS,ABS_PRESSURE,"digitizer Tip Pressure maps to absolute pressure"
	);
	hid_input_check_mapping(
		HID_DG_INRANGE,HID_MAIN_ITEM_VARIABLE,
		HID_DG_TOUCHPAD,EV_KEY,BTN_TOOL_FINGER,"touchpad In Range identifies a finger tool"
	);
	hid_input_check_mapping(
		HID_DG_INRANGE,HID_MAIN_ITEM_VARIABLE,
		HID_DG_PEN,EV_KEY,BTN_TOOL_PEN,"pen In Range identifies a pen tool"
	);
	hid_input_check_mapping(
		HID_GD_SYSTEM_POWER_DOWN,HID_MAIN_ITEM_VARIABLE,
		HID_GD_SYSTEM_CONTROL,EV_KEY,KEY_POWER,"System Power Down maps to the power key"
	);
	hid_input_check_mapping(
		HID_GD_SYSTEM_SLEEP,HID_MAIN_ITEM_VARIABLE,
		HID_GD_SYSTEM_CONTROL,EV_KEY,KEY_SLEEP,"System Sleep maps to the sleep key"
	);
	hid_input_check_mapping(
		HID_GD_SYSTEM_WAKE_UP,HID_MAIN_ITEM_VARIABLE,
		HID_GD_SYSTEM_CONTROL,EV_KEY,KEY_WAKEUP,"System Wake Up maps to the wake key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x221U,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_SEARCH,"Consumer Search maps to the search key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x223U,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_HOMEPAGE,"Consumer Home maps to the homepage key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x224U,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_BACK,"Consumer Back maps to the back key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x225U,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_FORWARD,"Consumer Forward maps to the forward key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x227U,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_REFRESH,"Consumer Refresh maps to the refresh key"
	);
	hid_input_check_mapping(
		HID_UP_CONSUMER|0x22aU,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,EV_KEY,KEY_BOOKMARKS,"Consumer Bookmarks maps to the bookmarks key"
	);
	hid_input_check(
		!hidinput_map_usage(&ninth_button,HID_MAIN_ITEM_VARIABLE,HID_GD_MOUSE)&&
		!ninth_button.mapped&&!ninth_button.type&&!ninth_button.code,
		"button usages beyond the named standard mouse range remain unmapped"
	);
	hid_input_check(
		!hidinput_map_usage(&unknown,HID_MAIN_ITEM_VARIABLE,0)&&
		!unknown.mapped&&!unknown.type&&!unknown.code,
		"unknown Consumer usages clear stale mapping state"
	);
	hidinput_configure_application(&input,HID_DG_TOUCHSCREEN);
	hid_input_check(
		input.kind==INPUT_DEVICE_TOUCHSCREEN&&input.properties==INPUT_PROP_DIRECT,
		"Touch Screen applications configure direct touchscreen input"
	);
	hidinput_configure_application(&input,HID_DG_TOUCHPAD);
	hid_input_check(
		input.kind==INPUT_DEVICE_TOUCHPAD&&input.properties==INPUT_PROP_POINTER,
		"Touch Pad applications configure pointer touchpad input"
	);
	hidinput_configure_application(&input,HID_DG_PEN);
	hid_input_check(
		input.kind==INPUT_DEVICE_TABLET&&input.properties==INPUT_PROP_POINTER,
		"Pen applications configure pointer tablet input"
	);
	hidinput_configure_application(&input,HID_GD_SYSTEM_CONTROL);
	hid_input_check(
		input.kind==INPUT_DEVICE_BUTTONS&&!input.properties,
		"System Control applications configure button input"
	);
	hidinput_configure_application(&input,HID_CP_CONSUMER_CONTROL);
	hid_input_check(
		input.kind==INPUT_DEVICE_REMOTE_CONTROL&&!input.properties,
		"Consumer Control applications configure remote-control input"
	);
	return hid_input_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	hid_input,"hid-input","generic HID input usage mapping self test",
	hid_input_selftest,SELFTEST_DEFAULT
);
