/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-input-capacity-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include<kernel/tests/selftest.h>

#define WINDOW_INPUT_CAPACITY_TEST_DEVICES 64U

static input_dev window_input_capacity_devices[WINDOW_INPUT_CAPACITY_TEST_DEVICES];
static unsigned window_input_capacity_registered;
static unsigned window_input_capacity_failures;

static void window_input_capacity_check(bool valid,const char*message){
	if(valid)return;
	window_input_capacity_failures++;
	log_error("FAIL: %s",message);
}

static int window_input_capacity_selftest(void){
	uintn_t flags;
	bool irq_preserved=false;
	window_input_capacity_failures=0;
	window_input_capacity_registered=0;
	memzero(window_input_capacity_devices,sizeof(window_input_capacity_devices));
	for(unsigned index=0;index<ARRAY_SIZE(window_input_capacity_devices);index++){
		input_dev*device=&window_input_capacity_devices[index];
		device->name="window-input-capacity";
		device->kind=INPUT_DEVICE_BUTTONS;
		if(index==0&&input_set_capability(device,EV_KEY,KEY_A)!=0){
			window_input_capacity_check(false,"configure the deferred window input source");
			break;
		}
		if(input_register_device(device)!=0){
			window_input_capacity_check(false,"input bridge grows beyond its former 32-source limit");
			break;
		}
		window_input_capacity_registered++;
	}
	window_input_capacity_check(
		window_input_capacity_registered==ARRAY_SIZE(window_input_capacity_devices),
		"all dynamically tracked window input devices register successfully"
	);
	if(window_input_capacity_registered){
		flags=irq_save();
		input_report_key(&window_input_capacity_devices[0],KEY_A,true);
		input_sync(&window_input_capacity_devices[0]);
		irq_preserved=!irq_enabled();
		irq_restore(flags);
		window_input_capacity_check(
			irq_preserved,
			"IRQ-originated window input frames are queued without restoring IRQs"
		);
	}
	while(window_input_capacity_registered){
		input_dev*device=&window_input_capacity_devices[--window_input_capacity_registered];
		window_input_capacity_check(
			input_unregister_device(device)==0,
			"dynamic window input sources disconnect cleanly"
		);
	}
	return window_input_capacity_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_input_capacity,"window-input-capacity","window input bridge dynamic capacity self test",
	window_input_capacity_selftest,SELFTEST_DEFAULT
);
