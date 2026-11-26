/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "hid-input-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/hid/hid.h"

extern int hidinput_hat_axis(int value,int minimum,int maximum,bool horizontal);

#define HID_INPUT_MULTIAXIS 0x00010008U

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

static void hid_input_consumer_mapping_test(void){
	static const struct{
		uint16_t usage;
		uint16_t type;
		uint16_t code;
		const char*message;
	}cases[]={
		{0x031,EV_KEY,KEY_RESTART,"Consumer Restart maps to the restart key"},
		{0x041,EV_KEY,KEY_SELECT,"Consumer Menu Pick maps to the select key"},
		{0x060,EV_KEY,KEY_INFO,"Consumer Data On Screen maps to the information key"},
		{0x072,EV_KEY,KEY_BRIGHTNESS_TOGGLE,"Consumer brightness toggle keeps its Linux key code"},
		{0x076,EV_KEY,KEY_CAMERA_ACCESS_ENABLE,"Consumer camera enable maps to its privacy key"},
		{0x08d,EV_KEY,KEY_PROGRAM,"Consumer program selection maps to the program key"},
		{0x09c,EV_KEY,KEY_CHANNELUP,"Consumer channel increment maps to channel up"},
		{0x0b8,EV_KEY,KEY_EJECTCD,"Consumer eject maps to the eject key"},
		{0x0bc,EV_KEY,KEY_MEDIA_REPEAT,"Consumer repeat maps to the media repeat key"},
		{0x0cf,EV_KEY,KEY_VOICECOMMAND,"Consumer voice command maps to the voice-command key"},
		{0x0d8,EV_KEY,KEY_DICTATE,"Consumer dictate maps to the dictate key"},
		{0x0e0,EV_ABS,ABS_VOLUME,"Consumer volume maps to the absolute volume axis"},
		{0x18a,EV_KEY,KEY_MAIL,"Consumer mail launch maps to the mail key"},
		{0x18f,EV_KEY,KEY_TASKMANAGER,"Consumer task manager launch maps to the task-manager key"},
		{0x21b,EV_KEY,KEY_COPY,"Consumer copy maps to the clipboard copy key"},
		{0x22d,EV_KEY,KEY_ZOOMIN,"Consumer zoom-in maps to the zoom-in key"},
		{0x1cb,EV_KEY,KEY_ASSISTANT,"Consumer assistant maps to the assistant key"},
		{0x2cc,EV_KEY,KEY_KBDINPUTASSIST_CANCEL,"Consumer input-assist cancel keeps its Linux key code"},
	};
	for(size_t index=0;index<ARRAY_SIZE(cases);index++)hid_input_check_mapping(
		HID_UP_CONSUMER|cases[index].usage,HID_MAIN_ITEM_VARIABLE,
		HID_CP_CONSUMER_CONTROL,cases[index].type,cases[index].code,cases[index].message
	);
}

static void hid_input_gamepad_mapping_test(input_dev*input){
	hid_usage hat={.hid=HID_GD_HAT,.type=EV_MAX,.code=KEY_MAX,.mapped=true};
	hid_input_check_mapping(
		HID_GD_X,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_ABS,ABS_X,"gamepad left-stick X keeps the Linux ABS_X axis"
	);
	hid_input_check_mapping(
		HID_GD_Y,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_ABS,ABS_Y,"gamepad left-stick Y keeps the Linux ABS_Y axis"
	);
	hid_input_check_mapping(
		HID_GD_Z,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_ABS,ABS_Z,"gamepad trigger axis keeps the Linux ABS_Z axis"
	);
	hid_input_check_mapping(
		HID_GD_RX,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_ABS,ABS_RX,"gamepad right-stick X keeps the Linux ABS_RX axis"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|1U,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_KEY,BTN_SOUTH,"gamepad button one maps to BTN_SOUTH"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|3U,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_KEY,BTN_C,"gamepad button three follows Linux's BTN_C mapping"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|4U,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_KEY,BTN_X,"gamepad button four follows Linux's BTN_X mapping"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|15U,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_KEY,BTN_THUMBR,"gamepad button fifteen maps to BTN_THUMBR"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|17U,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD,
		EV_KEY,BTN_TRIGGER_HAPPY,"gamepad button seventeen maps to the first happy trigger"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|1U,HID_MAIN_ITEM_VARIABLE,HID_GD_JOYSTICK,
		EV_KEY,BTN_JOYSTICK,"joystick button one follows Linux's joystick base"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|1U,HID_MAIN_ITEM_VARIABLE,HID_INPUT_MULTIAXIS,
		EV_KEY,BTN_SOUTH,"multi-axis gamepad button uses Linux gamepad mapping"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|17U,HID_MAIN_ITEM_VARIABLE,HID_GD_JOYSTICK,
		EV_KEY,BTN_TRIGGER_HAPPY,"joystick button seventeen maps to the first happy trigger"
	);
	hid_input_check(
		hidinput_map_usage(&hat,HID_MAIN_ITEM_VARIABLE,HID_GD_GAMEPAD)&&
		hat.type==EV_ABS&&hat.code==ABS_HAT0X&&hat.code2==ABS_HAT0Y&&hat.hat,
		"gamepad hat switch exposes both Linux hat axes"
	);
	hid_input_check(
		!hidinput_map_usage(&hat,HID_MAIN_ITEM_VARIABLE,HID_GD_MOUSE)&&
		!hat.mapped,"non-gamepad hat usages remain unmapped"
	);
	hid_input_check_mapping(
		HID_UP_BUTTON|1U,HID_MAIN_ITEM_VARIABLE,HID_GD_MOUSE,
		EV_KEY,BTN_LEFT,"non-gamepad button mapping remains a mouse button"
	);
	hidinput_configure_application(input,HID_GD_GAMEPAD);
	hid_input_check(
		input->kind==INPUT_DEVICE_GAMEPAD,
		"gamepad applications use a dedicated input source kind"
	);
}

static void hid_input_hat_range_test(void){
	static const int expected_x[]={0,1,1,1,0,-1,-1,-1};
	static const int expected_y[]={-1,-1,0,1,1,1,0,-1};
	for(int value=0;value<8;value++){
		hid_input_check(
			hidinput_hat_axis(value,0,7,true)==expected_x[value]&&
			hidinput_hat_axis(value,0,7,false)==expected_y[value],
			"eight-position hats preserve Linux direction order"
		);
	}
	hid_input_check(
		hidinput_hat_axis(0,0,3,true)==0&&hidinput_hat_axis(0,0,3,false)==-1&&
		hidinput_hat_axis(1,0,3,true)==1&&hidinput_hat_axis(1,0,3,false)==0&&
		hidinput_hat_axis(2,0,3,true)==0&&hidinput_hat_axis(2,0,3,false)==1&&
		hidinput_hat_axis(3,0,3,true)==-1&&hidinput_hat_axis(3,0,3,false)==0,
		"four-position hats scale their descriptor range"
	);
	hid_input_check(
		hidinput_hat_axis(10,10,13,true)==0&&hidinput_hat_axis(11,10,13,true)==1&&
		hidinput_hat_axis(12,10,13,true)==0&&hidinput_hat_axis(13,10,13,true)==-1,
		"offset hat ranges scale from their logical minimum"
	);
	hid_input_check(
		hidinput_hat_axis(8,0,7,true)==0&&hidinput_hat_axis(-1,0,7,false)==0&&
		hidinput_hat_axis(0,4,3,true)==0&&
		hidinput_hat_axis(INT32_MAX,INT32_MIN+1,INT32_MAX,true)==-1,
		"invalid and wide hat ranges stay bounded without overflow"
	);
}

static void hid_input_composite_application_test(void){
	static const uint8_t descriptor[]={
		0x05,0x0c,0x09,0x01,0xa1,0x01,
		0x09,0xe9,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,0x81,0x02,0xc0,
		0x05,0x01,0x09,0x05,0xa1,0x01,
		0x05,0x09,0x19,0x01,0x29,0x01,0x15,0x00,0x25,0x01,
		0x75,0x01,0x95,0x01,0x81,0x02,
		0x05,0x01,0x09,0x30,0x15,0x81,0x25,0x7f,
		0x75,0x08,0x95,0x01,0x81,0x02,0xc0,
	};
	usb_hcd hcd={0};
	usb_bus bus={.hcd=&hcd};
	usb_device udev={.bus=&bus};
	usb_interface interface={.udev=&udev};
	hid_device*hid=calloc(1,sizeof(*hid));
	int r;
	if(!hid){
		hid_input_check(false,"allocate the composite HID fixture");
		return;
	}
	hid->interface=&interface;
	strncpy(hid->name,"hid-input-composite-test",sizeof(hid->name)-1U);
	strncpy(hid->phys,"selftest/hid-composite",sizeof(hid->phys)-1U);
	r=hid_parse_report(hid,descriptor,sizeof(descriptor));
	hid_input_check(r==0,"parse a consumer-before-gamepad HID descriptor");
	if(!r)r=hidinput_connect(hid);
	hid_input_check(r==0&&hid->input.kind==INPUT_DEVICE_GAMEPAD,
		"a later gamepad collection classifies a composite HID source");
	hidinput_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
}

static void hid_input_multiaxis_application_test(void){
	static const uint8_t descriptor[]={
		0x05,0x0c,0x09,0x01,0xa1,0x01,
		0x09,0xe9,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x01,0x81,0x02,0xc0,
		0x05,0x01,0x09,0x08,0xa1,0x01,
		0x05,0x09,0x19,0x01,0x29,0x01,0x15,0x00,0x25,0x01,
		0x75,0x01,0x95,0x01,0x81,0x02,
		0x05,0x01,0x09,0x30,0x15,0x81,0x25,0x7f,
		0x75,0x08,0x95,0x01,0x81,0x02,
		0x09,0x31,0x15,0x81,0x25,0x7f,
		0x75,0x08,0x95,0x01,0x81,0x02,0xc0,
	};
	usb_hcd hcd={0};
	usb_bus bus={.hcd=&hcd};
	usb_device udev={.bus=&bus};
	usb_interface interface={.udev=&udev};
	hid_device*hid=calloc(1,sizeof(*hid));
	int r;
	if(!hid){
		hid_input_check(false,"allocate the multi-axis HID fixture");
		return;
	}
	hid->interface=&interface;
	strncpy(hid->name,"hid-input-multiaxis-test",sizeof(hid->name)-1U);
	strncpy(hid->phys,"selftest/hid-multiaxis",sizeof(hid->phys)-1U);
	r=hid_parse_report(hid,descriptor,sizeof(descriptor));
	hid_input_check(r==0,"parse a Consumer-before-Multi-axis HID descriptor");
	if(!r)r=hidinput_connect(hid);
	hid_input_check(r==0&&hid->input.kind==INPUT_DEVICE_GAMEPAD,
		"multi-axis button and stick capabilities classify a gamepad source");
	hidinput_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
}

static bool hid_input_has_sync(input_dev*input){
	input_event_data*events=malloc(INPUT_EVENT_QUEUE_LEN*sizeof(*events));
	bool found=false;
	size_t count;
	if(unlikely(!events)){
		hid_input_check(false,"allocate the HID input event inspection buffer");
		return false;
	}
	count=input_fetch_events(input,events,INPUT_EVENT_QUEUE_LEN);
	for(size_t i=0;i<count;i++)if(events[i].type==EV_SYN&&events[i].code==SYN_REPORT){
		found=true;
		break;
	}
	free(events);
	return found;
}

static void hid_input_dial_descriptor_case(
	const uint8_t*descriptor,size_t descriptor_length,
	const uint8_t*report,unsigned expected_type,unsigned expected_code,
	int expected_value,const char*message
){
	usb_hcd hcd={0};
	usb_bus bus={.hcd=&hcd};
	usb_device udev={.bus=&bus};
	usb_interface interface={.udev=&udev};
	hid_device*hid=calloc(1,sizeof(*hid));
	input_event_data events[4];
	size_t count=0;
	int r;
	if(unlikely(!hid)){
		hid_input_check(false,"allocate the HID Dial descriptor fixture");
		return;
	}
	hid->interface=&interface;
	strncpy(hid->name,"hid-input-dial-test",sizeof(hid->name)-1U);
	strncpy(hid->phys,"selftest/hid-dial",sizeof(hid->phys)-1U);
	r=hid_parse_report(hid,descriptor,descriptor_length);
	hid_input_check(r==0,"parse a HID Dial report descriptor");
	if(!r)r=hidinput_connect(hid);
	hid_input_check(r==0,"connect a HID Dial input from its descriptor");
	if(!r){
		hid_input_check(
			input_test_capability(&hid->input,expected_type,expected_code),
			message
		);
		r=hidinput_report(hid,(uint8_t*)report,1);
		count=input_fetch_events(&hid->input,events,ARRAY_SIZE(events));
		hid_input_check(
			r==0&&count>=2&&events[0].type==expected_type&&
			events[0].code==expected_code&&events[0].value==expected_value&&
			events[count-1U].type==EV_SYN&&events[count-1U].code==SYN_REPORT,
			message
		);
	}
	hidinput_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
}

static void hid_input_dial_descriptor_test(void){
	static const uint8_t absolute_descriptor[]={
		0x05,0x01,0x09,0x02,0xa1,0x01,
		0x09,0x37,0x15,0x00,0x25,0x7f,0x75,0x08,0x95,0x01,0x81,0x02,
		0xc0,
	};
	static const uint8_t relative_descriptor[]={
		0x05,0x01,0x09,0x02,0xa1,0x01,
		0x09,0x37,0x15,0x80,0x25,0x7f,0x75,0x08,0x95,0x01,0x81,0x06,
		0xc0,
	};
	static const uint8_t absolute_report[]={42};
	static const uint8_t relative_report[]={3};
	hid_input_dial_descriptor_case(
		absolute_descriptor,sizeof(absolute_descriptor),absolute_report,
		EV_ABS,ABS_RUDDER,42,"an absolute HID Dial reports ABS_RUDDER"
	);
	hid_input_dial_descriptor_case(
		relative_descriptor,sizeof(relative_descriptor),relative_report,
		EV_REL,REL_DIAL,3,"a relative HID Dial reports REL_DIAL"
	);
}

static void hid_input_multitouch_test(void){
	static const uint8_t descriptor[]={
		0x05,0x0d,0x09,0x04,0xa1,0x01,
		0x09,0x22,0xa1,0x02,
		0x09,0x51,0x15,0x00,0x25,0x0f,0x75,0x08,0x95,0x02,0x81,0x02,
		0x09,0x42,0x15,0x00,0x25,0x01,0x75,0x08,0x95,0x02,0x81,0x02,
		0x05,0x01,
		0x09,0x30,0x15,0x00,0x26,0xff,0x03,0x75,0x10,0x95,0x02,0x81,0x02,
		0x09,0x31,0x15,0x00,0x26,0xff,0x03,0x75,0x10,0x95,0x02,0x81,0x02,
		0x05,0x0d,
		0x09,0x30,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,0x02,0x81,0x02,
		0x09,0x48,0x15,0x00,0x25,0x64,0x75,0x08,0x95,0x02,0x81,0x02,
		0x09,0x49,0x15,0x00,0x25,0x64,0x75,0x08,0x95,0x02,0x81,0x02,
		0xc0,
		0x09,0x54,0x15,0x00,0x25,0x03,0x75,0x08,0x95,0x01,0x81,0x02,
		0x09,0x55,0x15,0x00,0x25,0x03,0x75,0x08,0x95,0x01,0xb1,0x02,
		0xc0,
	};
	uint8_t first[]={5,9,1,1,100,0,32,3,200,0,88,2,20,30,10,20,15,10,3};
	uint8_t continuation[]={12,0,1,0,44,1,0,0,144,1,0,0,40,0,12,0,11,0,0};
	uint8_t reordered[]={9,5,1,1,42,3,110,0,98,2,210,0,31,21,22,11,12,16,2};
	uint8_t single[]={9,5,1,0,52,3,120,0,108,2,220,0,32,0,23,0,13,0,1};
	uint8_t empty[]={0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
	usb_hcd hcd={0};
	usb_bus bus={.hcd=&hcd};
	usb_device udev={.bus=&bus};
	usb_interface interface={.udev=&udev};
	hid_device*hid=calloc(1,sizeof(*hid));
	int r;
	if(unlikely(!hid)){
		hid_input_check(false,"allocate the descriptor-aware multitouch HID fixture");
		return;
	}
	hid->interface=&interface;
	strncpy(hid->name,"hid-input-multitouch-test",sizeof(hid->name)-1U);
	strncpy(hid->phys,"selftest/hid-multitouch",sizeof(hid->phys)-1U);
	if((r=hid_parse_report(hid,descriptor,sizeof(descriptor)))!=0){
		hid_input_check(false,"parse a parallel multitouch HID descriptor");
		hid_release_reports(hid);
		free(hid);
		return;
	}
	if((r=hidinput_connect(hid))!=0){
		hid_input_check(false,"connect a descriptor-aware multitouch HID input");
		hidinput_disconnect(hid);
		hid_release_reports(hid);
		free(hid);
		return;
	}
	hid_input_check(
		hid->input.kind==INPUT_DEVICE_TOUCHSCREEN&&hid->input.mt_slot_count==3U&&
		input_test_capability(&hid->input,EV_ABS,ABS_MT_POSITION_X)&&
		input_test_capability(&hid->input,EV_ABS,ABS_MT_POSITION_Y)&&
		input_test_capability(&hid->input,EV_ABS,ABS_MT_PRESSURE)&&
		!input_test_capability(&hid->input,EV_ABS,ABS_X),
		"configure a direct three-slot MT input without legacy contact axes"
	);
	r=hidinput_report(hid,first,sizeof(first));
	hid_input_check(
		r==0&&hid->input.mt_active==(BIT(0)|BIT(1))&&!hid_input_has_sync(&hid->input),
		"hold an incomplete three-contact HID frame without publishing SYN_REPORT"
	);
	r=hidinput_report(hid,continuation,sizeof(continuation));
	hid_input_check(
		r==0&&hid->input.mt_active==(BIT(0)|BIT(1)|BIT(2))&&hid_input_has_sync(&hid->input)&&
		hid->input.mt_values[2][ABS_MT_POSITION_X-INPUT_MT_VALUE_MIN]==300&&
		hid->input.mt_values[2][ABS_MT_PRESSURE-INPUT_MT_VALUE_MIN]==40,
		"complete a hybrid multitouch frame from a zero-count continuation packet"
	);
	r=hidinput_report(hid,reordered,sizeof(reordered));
	hid_input_check(
		r==0&&hid->input.mt_active==(BIT(0)|BIT(1))&&hid_input_has_sync(&hid->input)&&
		hid->input.mt_values[0][ABS_MT_POSITION_X-INPUT_MT_VALUE_MIN]==110&&
		hid->input.mt_values[1][ABS_MT_POSITION_X-INPUT_MT_VALUE_MIN]==810&&
		hid->input.mt_values[0][ABS_MT_TOUCH_MAJOR-INPUT_MT_VALUE_MIN]==16&&
		hid->input.mt_values[1][ABS_MT_TOUCH_MAJOR-INPUT_MT_VALUE_MIN]==22,
		"preserve slots by Contact ID when descriptor contact order changes"
	);
	r=hidinput_report(hid,single,sizeof(single));
	hid_input_check(
		r==0&&hid->input.mt_active==BIT(1)&&hid_input_has_sync(&hid->input)&&
		hid->input.mt_values[1][ABS_MT_POSITION_Y-INPUT_MT_VALUE_MIN]==620,
		"release contacts omitted from a smaller Contact Count frame"
	);
	r=hidinput_report(hid,empty,sizeof(empty));
	hid_input_check(
		r==0&&!hid->input.mt_active&&hid_input_has_sync(&hid->input)&&
		!(hid->input.keystate[BTN_TOUCH/64U]&BIT(BTN_TOUCH%64U)),
		"release every slot and BTN_TOUCH on a zero-contact frame"
	);
	hidinput_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
}

extern bool usb_hid_items_use_report_id(const uint8_t *item, size_t length);

static void hid_input_report_id_test(void)
{
	/* Usage Page, Usage, Collection, Logical Maximum 0x0085 (data, not an ID), End. */
	static const uint8_t boot[] = {
		0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x26, 0x85, 0x00, 0xc0,
	};
	/* A long item whose payload contains 0x85, then a real Report ID 2. */
	static const uint8_t numbered[] = { 0xfe, 0x02, 0x10, 0x85, 0x85, 0x85, 0x02, 0xc0 };
	static const uint8_t long_only[] = { 0xfe, 0x02, 0x10, 0x85, 0x85, 0xc0 };

	hid_input_check(!usb_hid_items_use_report_id(boot, sizeof(boot)),
			"item data bytes equal to the Report ID prefix are not IDs");
	hid_input_check(usb_hid_items_use_report_id(numbered, sizeof(numbered)),
			"a Report ID after a long item is detected");
	hid_input_check(!usb_hid_items_use_report_id(long_only, sizeof(long_only)),
			"long item payloads are skipped as data");
}

static void hid_input_overflow_test(void){
	static const uint8_t descriptor[]={
		0x05,0x01,0x09,0x02,0xa1,0x01,
		0x17,0x00,0x00,0x00,0x80,
		0x26,0xff,0xff,0xff,0x7f,
		0x09,0x00,0x75,0x20,0x95,0x01,0x81,0x02,0xc0
	};
	hid_device*hid=calloc(1,sizeof(*hid));
	if(!hid){
		hid_input_check(false,"allocate the HID overflow fixture");
		return;
	}
	int parsed=hid_parse_report(hid,descriptor,sizeof(descriptor));
	if(parsed!=EINVAL)log_error("HID parse returned %s",strerror(parsed));
	hid_input_check(parsed==EINVAL,
		"reject an array range that would underflow its usage index");
	hid_release_reports(hid);
	free(hid);
}

static int hid_input_selftest(void){
	hid_usage unknown={.hid=HID_UP_CONSUMER|0xffffU,.type=EV_KEY,.code=KEY_A,.mapped=true};
	hid_usage ninth_button={.hid=HID_UP_BUTTON|9U,.type=EV_KEY,.code=KEY_A,.mapped=true};
	input_dev*input;

	hid_input_failures=0;
	if(unlikely(!(input=calloc(1,sizeof(*input))))){
		hid_input_check(false,"allocate the HID application input fixture");
		return ENOMEM;
	}
	hid_input_gamepad_mapping_test(input);
	hid_input_hat_range_test();
	hid_input_composite_application_test();
	hid_input_multiaxis_application_test();
	hid_input_check_mapping(
		HID_CP_AC_PAN,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		0,EV_REL,REL_HWHEEL,"Consumer AC Pan maps to horizontal wheel motion"
	);
	hid_input_check_mapping(
		HID_GD_WHEEL,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		0,EV_REL,REL_WHEEL,"generic desktop Wheel remains vertical wheel motion"
	);
	hid_input_check_mapping(
		HID_GD_DIAL,HID_MAIN_ITEM_VARIABLE|HID_MAIN_ITEM_RELATIVE,
		0,EV_REL,REL_DIAL,"a relative HID Dial reports Linux dial detents"
	);
	hid_input_check_mapping(
		HID_GD_DIAL,HID_MAIN_ITEM_VARIABLE,
		0,EV_ABS,ABS_RUDDER,"an absolute HID Dial reports Linux rudder coordinates"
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
	hid_input_consumer_mapping_test();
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
	hidinput_configure_application(input,HID_DG_TOUCHSCREEN);
	hid_input_check(
		input->kind==INPUT_DEVICE_TOUCHSCREEN&&input->properties==INPUT_PROP_DIRECT,
		"Touch Screen applications configure direct touchscreen input"
	);
	hidinput_configure_application(input,HID_DG_TOUCHPAD);
	hid_input_check(
		input->kind==INPUT_DEVICE_TOUCHPAD&&input->properties==INPUT_PROP_POINTER,
		"Touch Pad applications configure pointer touchpad input"
	);
	hidinput_configure_application(input,HID_DG_PEN);
	hid_input_check(
		input->kind==INPUT_DEVICE_TABLET&&input->properties==INPUT_PROP_POINTER,
		"Pen applications configure pointer tablet input"
	);
	hidinput_configure_application(input,HID_GD_SYSTEM_CONTROL);
	hid_input_check(
		input->kind==INPUT_DEVICE_BUTTONS&&!input->properties,
		"System Control applications configure button input"
	);
	hidinput_configure_application(input,HID_CP_CONSUMER_CONTROL);
	hid_input_check(
		input->kind==INPUT_DEVICE_REMOTE_CONTROL&&!input->properties,
		"Consumer Control applications configure remote-control input"
	);
	hid_input_dial_descriptor_test();
	hid_input_multitouch_test();
	hid_input_report_id_test();
	hid_input_overflow_test();
	free(input);
	return hid_input_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	hid_input,"hid-input","generic HID input usage mapping self test",
	hid_input_selftest,SELFTEST_DEFAULT
);
