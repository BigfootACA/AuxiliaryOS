/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bluetooth-hid-test"
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/hid/hid.h"

static unsigned passed,failed,outputs;
static uint8_t led;

static bool check(bool ok,const char*text){if(ok)passed++;else failed++,log_error("FAIL: %s",text);return ok;}

static int raw_request(hid_device*hid,unsigned id,uint8_t*data,size_t len,unsigned type,bool get,size_t*actual){
	(void)hid;(void)id;
	if(get||type!=HID_OUTPUT_REPORT||len!=2||data[0])return EINVAL;
	outputs++;led=data[1];*actual=len;
	return 0;
}

static const struct hid_ll_driver transport={.raw_request=raw_request};
static const uint8_t keyboard_descriptor[]={
	0x05,1,0x09,6,0xa1,1,0x05,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,
	0x75,1,0x95,8,0x81,2,0x95,1,0x75,8,0x81,1,0x95,5,0x75,1,
	0x05,8,0x19,1,0x29,5,0x91,2,0x95,1,0x75,3,0x91,1,0x95,6,
	0x75,8,0x15,0,0x25,0x65,0x05,7,0x19,0,0x29,0x65,0x81,0,0xc0,
};

static int bluetooth_hid_selftest(void){
	passed=failed=outputs=0;
	input_id id={.bustype=BUS_BLUETOOTH,.vendor=0x1234,.product=0x5678,.version=1};
	hid_device*hid=hid_allocate_device(NULL,&id,"Bluetooth keyboard model","bluetooth/input0",&transport,NULL);
	if(!hid){check(false,"allocate a transport-independent HID device");return EIO;}
	if(!check(!hid_add_device(hid,keyboard_descriptor,sizeof(keyboard_descriptor)),"register Bluetooth HID without a USB interface"))goto done;
	check(hid->input.id.bustype==BUS_BLUETOOTH&&hid->input.id.vendor==id.vendor&&hid->hidraw,
		"input and hidraw use the Bluetooth transport identity");
	check(input_test_capability(&hid->input,EV_KEY,KEY_A)&&input_test_capability(&hid->input,EV_LED,LED_CAPSL),
		"the common descriptor parser maps Bluetooth keys and LEDs");
	uint8_t report[8]={0,0,4};
	check(!hid_input_report(hid,report,sizeof(report)),"deliver a Bluetooth input report through the common HID core");
	input_event_data events[16];
	size_t count=input_fetch_events(&hid->input,events,ARRAY_SIZE(events));
	bool pressed=false;
	for(size_t i=0;i<count;i++)if(events[i].type==EV_KEY&&events[i].code==KEY_A&&events[i].value==1)pressed=true;
	check(pressed,"Bluetooth HID generates the native key-down event");
	memset(report,0,sizeof(report));hid_input_report(hid,report,sizeof(report));
	count=input_fetch_events(&hid->input,events,ARRAY_SIZE(events));
	bool released=false;
	for(size_t i=0;i<count;i++)if(events[i].type==EV_KEY&&events[i].code==KEY_A&&!events[i].value)released=true;
	check(released,"Bluetooth HID generates the native key-up event");
	check(!hid->input.output_event(&hid->input,EV_LED,LED_CAPSL,1)&&outputs==1&&(led&2),
		"LED output routes to the Bluetooth low-level transport");
done:
	hid_destroy_device(hid);
	log_info("Bluetooth HID abstraction self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth_hid,"bluetooth-hid","Bluetooth generic HID transport",bluetooth_hid_selftest,SELFTEST_DEFAULT);
