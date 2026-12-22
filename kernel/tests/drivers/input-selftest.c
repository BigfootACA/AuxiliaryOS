/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic input framework self tests
 */

#define TAG "input-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include<kernel/core/driver.h>
#include<libfdt.h>

#define TEST_DEVICES 5

typedef struct handler_state{
	unsigned connects;
	unsigned disconnects;
	unsigned events;
	unsigned last_type;
	unsigned last_code;
	int last_value;
	input_device_kind match_kind;
}handler_state;

typedef struct consume_state{
	unsigned seen;
	unsigned power;
	bool swallow;
}consume_state;

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
	}else{
		failed++;
		log_error("FAIL: %s",what);
	}
}

static void touchscreen_properties_selftest(void){
	static const char*const flags[]={"touchscreen-inverted-x","touchscreen-inverted-y","touchscreen-swapped-x-y"};
	struct{
		input_dev input;
		device parent;
		uint32_t storage[256];
		fdt tree;
	}*f=zalloc(sizeof(*f));
	touchscreen_properties prop;
	if(!f){check(false,"allocate touchscreen property fixture");return;}
	f->tree=f->storage;
	f->parent.of=(of_node){.fdt=&f->tree,.node=0};
	for(unsigned mt=0;mt<2;mt++){
		unsigned x=mt?ABS_MT_POSITION_X:ABS_X,y=mt?ABS_MT_POSITION_Y:ABS_Y;
		if(fdt_create_empty_tree(f->tree,sizeof(f->storage))){check(false,"create transform device tree");break;}
		f->input=(input_dev){.name="input-test-transform",.dev=&f->parent,.kind=INPUT_DEVICE_TOUCHSCREEN};
		check(!input_set_abs_params(&f->input,x,0,239,0,0,0)&&
			!input_set_abs_params(&f->input,y,0,399,0,0,0),"configure controller coordinate defaults");
		check(!touchscreen_parse_properties(&f->input,mt,&prop)&&prop.max_x==239&&prop.max_y==399,
			"retain controller ranges when size properties are absent");
		check(!fdt_setprop_u32(f->tree,0,"touchscreen-size-x",300)&&
			!fdt_setprop_u32(f->tree,0,"touchscreen-size-y",500),"set explicit touchscreen dimensions");
		if(input_register_device(&f->input)){check(false,"register transform fixture");break;}
		for(unsigned mask=0;mask<8;mask++){
			for(unsigned bit=0;bit<ARRAY_SIZE(flags);bit++){
				if(mask&BIT(bit))fdt_setprop(f->tree,0,flags[bit],NULL,0);
				else fdt_delprop(f->tree,0,flags[bit]);
			}
			check(!touchscreen_parse_properties(&f->input,mt,&prop)&&prop.max_x==299&&prop.max_y==499,
				"preserve raw coordinate limits before transforms");
			check(f->input.absinfo[x].maximum==((mask&4)?499:299)&&
				f->input.absinfo[y].maximum==((mask&4)?299:499),"advertise swapped absolute axis ranges");
			unsigned px=(mask&1)?228:71,py=(mask&2)?367:132;
			touchscreen_report_pos(&f->input,&prop,71,132,mt);
			check(f->input.absinfo[x].value==((mask&4)?py:px)&&
				f->input.absinfo[y].value==((mask&4)?px:py),"invert raw axes before swapping coordinates");
			px=(mask&1)?0:299,py=(mask&2)?0:499;
			touchscreen_report_pos(&f->input,&prop,UINT32_MAX,UINT32_MAX,mt);
			check(f->input.absinfo[x].value==((mask&4)?py:px)&&
				f->input.absinfo[y].value==((mask&4)?px:py),"clamp raw coordinates before inversion");
		}
		if(input_unregister_device(&f->input)){check(false,"unregister transform fixture");return;}
	}
	free(f);
}

static bool test_match(input_dev*dev,void*data){
	handler_state*state=data;
	return state->match_kind==INPUT_DEVICE_GENERIC||dev->kind==state->match_kind;
}

static int test_connect(input_dev*dev,void*data){
	handler_state*state=data;
	(void)dev;
	state->connects++;
	return 0;
}

static void test_disconnect(input_dev*dev,void*data){
	handler_state*state=data;
	(void)dev;
	state->disconnects++;
}

static void test_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	handler_state*state=data;
	(void)dev;
	state->events++;
	state->last_type=type;
	state->last_code=code;
	state->last_value=value;
}

static bool test_consume(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	consume_state*state=data;
	(void)dev;
	state->seen++;
	if(type!=EV_KEY||code!=KEY_POWER)return false;
	if(value)state->power++;
	return state->swallow;
}

static bool consume_match(input_dev*dev,void*data){
	(void)dev;
	(void)data;
	return true;
}

static void consume_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;
	(void)type;
	(void)code;
	(void)value;
	(void)data;
}

static int fail_connect(input_dev*dev,void*data){
	(void)dev;
	(void)data;
	return EIO;
}

static int configure_devices(input_dev*devs){
	int r;
	devs[0]=(input_dev){
		.name="input-test-keyboard",
		.kind=INPUT_DEVICE_KEYBOARD,
		.id={
			.bustype=BUS_USB,
			.vendor=0x1234,
			.product=1,
		},
	};
	if((r=input_set_capability(&devs[0],EV_KEY,KEY_A))!=0)return r;
	if((r=input_set_capability(&devs[0],EV_KEY,KEY_POWER))!=0)return r;
	if((r=input_set_capability(&devs[0],EV_MSC,MSC_SCAN))!=0)return r;
	if((r=input_set_capability(&devs[0],EV_LED,LED_CAPSL))!=0)return r;
	devs[1]=(input_dev){
		.name="input-test-mouse",
		.kind=INPUT_DEVICE_MOUSE,
		.properties=INPUT_PROP_POINTER,
		.id={
			.bustype=BUS_USB,
			.product=2,
		},
	};
	if((r=input_set_capability(&devs[1],EV_KEY,BTN_LEFT))!=0)return r;
	if((r=input_set_capability(&devs[1],EV_REL,REL_X))!=0)return r;
	if((r=input_set_capability(&devs[1],EV_REL,REL_Y))!=0)return r;
	if((r=input_set_capability(&devs[1],EV_REL,REL_WHEEL))!=0)return r;
	devs[2]=(input_dev){
		.name="input-test-touchpad",
		.kind=INPUT_DEVICE_TOUCHPAD,
		.properties=INPUT_PROP_POINTER|INPUT_PROP_BUTTONPAD,
		.id={
			.bustype=BUS_I2C,
			.product=3,
		},
	};
	if((r=input_set_capability(&devs[2],EV_KEY,BTN_TOUCH))!=0)return r;
	if((r=input_set_abs_params(&devs[2],ABS_X,0,1000,2,0,10))!=0)return r;
	if((r=input_set_abs_params(&devs[2],ABS_Y,0,600,2,0,10))!=0)return r;
	if((r=input_set_abs_params(&devs[2],ABS_PRESSURE,0,255,0,0,1))!=0)return r;
	devs[3]=(input_dev){
		.name="input-test-touchscreen",
		.kind=INPUT_DEVICE_TOUCHSCREEN,
		.properties=INPUT_PROP_DIRECT,
		.id={
			.bustype=BUS_I2C,
			.product=4,
		},
	};
	if((r=input_set_capability(&devs[3],EV_KEY,BTN_TOUCH))!=0)return r;
	if((r=input_set_abs_params(&devs[3],ABS_X,0,1920,0,0,20))!=0)return r;
	if((r=input_set_abs_params(&devs[3],ABS_Y,0,1080,0,0,20))!=0)return r;
	devs[4]=(input_dev){
		.name="input-test-buttons",
		.kind=INPUT_DEVICE_BUTTONS,
		.id={
			.bustype=BUS_HOST,
			.product=5,
		},
	};
	if((r=input_set_capability(&devs[4],EV_KEY,KEY_VOLUMEUP))!=0)return r;
	return input_set_capability(&devs[4],EV_SW,SW_LID);
}

static int input_selftest(void){
	input_handler all_handler;
	input_handler touch_handler;
	input_handler bad_handler;
	input_handler consume_handler;
	handler_state all_state;
	handler_state touch_state;
	consume_state consumed;
	input_event_data*events;
	input_dev*devs;
	size_t count;
	unsigned i;
	unsigned base_connects;
	int r;
	passed=failed=0;
	devs=zalloc(sizeof(*devs)*TEST_DEVICES);
	events=zalloc(sizeof(*events)*INPUT_EVENT_QUEUE_LEN);
	if(unlikely(!devs||!events)){
		free(devs);
		free(events);
		RET(ENOMEM);
	}
	memzero(&all_state,sizeof(all_state));
	memzero(&touch_state,sizeof(touch_state));
	memzero(&consumed,sizeof(consumed));
	all_state.match_kind=INPUT_DEVICE_GENERIC;
	touch_state.match_kind=INPUT_DEVICE_TOUCHSCREEN;
	all_handler=(input_handler){
		.match=test_match,
		.connect=test_connect,
		.disconnect=test_disconnect,
		.event=test_event,
		.data=&all_state,
	};
	touch_handler=(input_handler){
		.match=test_match,
		.connect=test_connect,
		.disconnect=test_disconnect,
		.event=test_event,
		.data=&touch_state,
	};
	bad_handler=(input_handler){
		.match=test_match,
		.connect=fail_connect,
		.event=test_event,
		.data=&touch_state,
	};
	consume_handler=(input_handler){
		.match=consume_match,
		.consume=test_consume,
		.event=consume_event,
		.data=&consumed,
	};
	log_debug("=== input self test start ===");
	check(configure_devices(devs)==0,"configure five input device classes");
	check(input_set_abs_params(&devs[2],ABS_X,10,0,0,0,0)==EINVAL,"reject an invalid absolute axis range");
	check(input_register_handler(&all_handler)==0,"register a handler before devices");
	base_connects=all_state.connects;
	for(i=0;i<TEST_DEVICES;i++){
		r=input_register_device(&devs[i]);
		if(r)break;
	}
	check(i==TEST_DEVICES,"register keyboard, mouse, touch and button devices");
	check(all_state.connects==base_connects+TEST_DEVICES,"connect a handler to keyboard, mouse, touch and buttons");
	check(input_find_device(devs[1].name)==&devs[1],"find a registered input device");
	check(input_register_device(&devs[1])==EEXIST,"reject duplicate device registration");
	input_report_msc(&devs[0],MSC_SCAN,0x04);
	input_report_key(&devs[0],KEY_A,true);
	input_report_key(&devs[0],KEY_A,false);
	input_sync(&devs[0]);
	count=input_fetch_events(&devs[0],events,INPUT_EVENT_QUEUE_LEN);
	check(
		count==4&&events[0].type==EV_MSC&&events[1].code==KEY_A&&events[2].value==0&&events[3].type==EV_SYN,
		"queue a keyboard scan, key transition and sync frame"
	);
	input_report_rel(&devs[1],REL_X,12);
	input_report_rel(&devs[1],REL_Y,-7);
	input_report_rel(&devs[1],REL_WHEEL,1);
	input_report_key(&devs[1],BTN_LEFT,true);
	input_sync(&devs[1]);
	count=input_fetch_events(&devs[1],events,INPUT_EVENT_QUEUE_LEN);
	check(count==5&&events[0].value==12&&events[1].value== -7&&events[3].code==BTN_LEFT,"report mouse motion, wheel and button events");
	input_report_abs(&devs[2],ABS_X,1200);
	input_report_abs(&devs[2],ABS_Y,300);
	input_report_abs(&devs[2],ABS_PRESSURE,80);
	input_report_key(&devs[2],BTN_TOUCH,true);
	input_sync(&devs[2]);
	count=input_fetch_events(&devs[2],events,INPUT_EVENT_QUEUE_LEN);
	check(count==5&&events[0].value==1000&&devs[2].absinfo[ABS_X].value==1000,"clamp and queue touchpad coordinates and pressure");
	check(input_register_handler(&touch_handler)==0&&touch_state.connects==1,"connect a touchscreen handler after device registration");
	input_report_abs(&devs[3],ABS_X,960);
	input_report_abs(&devs[3],ABS_Y,540);
	input_report_key(&devs[3],BTN_TOUCH,true);
	input_sync(&devs[3]);
	check(touch_state.events==4&&touch_state.last_type==EV_SYN,"dispatch touchscreen coordinates only to a matching handler");
	input_report_key(&devs[4],KEY_VOLUMEUP,true);
	input_report_switch(&devs[4],SW_LID,true);
	input_sync(&devs[4]);
	count=input_fetch_events(&devs[4],events,INPUT_EVENT_QUEUE_LEN);
	check(count==3&&events[0].code==KEY_VOLUMEUP&&events[1].type==EV_SW,"report physical button and switch state");
	input_flush_events(&devs[1]);
	for(i=0;i<INPUT_EVENT_QUEUE_LEN+1;i++)input_report_rel(&devs[1],REL_X,(int)i+1);
	count=input_fetch_events(&devs[1],events,INPUT_EVENT_QUEUE_LEN);
	check(
		count==INPUT_EVENT_QUEUE_LEN&&devs[1].dropped_events==1&&events[0].value==2&&events[count-1].value==(int)INPUT_EVENT_QUEUE_LEN+1,
		"bound an overflowing event queue and preserve newest events"
	);
	check(input_register_handler(&bad_handler)==EIO&&!bad_handler.registered,"roll back a handler whose connect callback fails");
	/* With no matching device it registers, and it lives on this stack. */
	if(bad_handler.registered)(void)input_unregister_handler(&bad_handler);
	check(input_register_handler(&consume_handler)==0,"register an event consumer");
	{
		unsigned events_before=all_state.events;
		input_flush_events(&devs[0]);
		consumed.swallow=true;
		consumed.power=0;
		input_report_key(&devs[0],KEY_POWER,true);
		input_report_key(&devs[0],KEY_POWER,false);
		input_sync(&devs[0]);
		count=input_fetch_events(&devs[0],events,INPUT_EVENT_QUEUE_LEN);
		check(consumed.power==1&&count==1&&events[0].type==EV_SYN&&
			all_state.events==events_before+1,
			"a consumer hides a swallowed key from userspace and handlers");
		check(input_grab_device(&devs[0],&all_handler)==0,
			"grab a device with another handler");
		events_before=all_state.events;
		consumed.power=0;
		input_report_key(&devs[0],KEY_POWER,true);
		input_sync(&devs[0]);
		count=input_fetch_events(&devs[0],events,INPUT_EVENT_QUEUE_LEN);
		check(consumed.power==1,"a consumer sees power while the device is grabbed");
		check(count==1,"a grabbed device queues only the unconsumed sync");
		check(all_state.events==events_before+1&&all_state.last_type==EV_SYN,
			"the exclusive grab receives only the unconsumed sync");
		check(input_release_device(&devs[0],&all_handler)==0,"release the test grab");
		consumed.swallow=false;
	}
	check(input_unregister_handler(&consume_handler)==0,"unregister the event consumer");
	check(input_unregister_handler(&touch_handler)==0&&touch_state.disconnects>=1,"disconnect a device-specific handler");
	for(i=0;i<TEST_DEVICES;i++)input_unregister_device(&devs[i]);
	check(all_state.disconnects==TEST_DEVICES,"disconnect handlers during device teardown");
	check(input_unregister_handler(&all_handler)==0,"unregister the remaining handler");
	check(input_find_device(devs[1].name)==NULL,"remove devices from the registry");
	touchscreen_properties_selftest();
	log_info("=== input self test done: %zu passed, %zu failed ===",passed,failed);
	free(events);
	free(devs);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(input,"input","input self test",input_selftest,SELFTEST_DEFAULT);
