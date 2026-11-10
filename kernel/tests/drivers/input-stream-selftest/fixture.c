/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"input-stream-fixture.h"
#include<errno.h>
#include<string.h>

static void fixture_wake(void*context){
	unsigned*count=context;
	__atomic_fetch_add(count,1,__ATOMIC_RELEASE);
}

static bool fixture_match(input_dev*dev,void*context){
	input_stream_fixture*fixture=context;
	return dev==&fixture->dev;
}

static void fixture_event(input_dev*dev,unsigned type,unsigned code,int value,void*context){
	(void)dev;
	(void)type;
	(void)code;
	(void)value;
	(void)context;
}

static int fixture_output(input_dev*dev,unsigned type,unsigned code,int value){
	input_stream_fixture*fixture=dev->driver_data;
	fixture->output_calls++;
	fixture->output_type=type;
	fixture->output_code=code;
	fixture->output_value=value;
	if(__atomic_load_n(&fixture->hold_output,__ATOMIC_ACQUIRE)){
		complete_all(&fixture->output_entered);
		return selftest_wait_completion(&fixture->output_release);
	}
	return 0;
}

int input_stream_fixture_create(input_stream_fixture*fixture){
	int r;
	fixture->dev=(input_dev){
		.name="input-stream-fixture",
		.phys="virtual/input-stream-fixture",
		.uniq="input-stream-retained-metadata",
		.driver_data=fixture,
		.kind=INPUT_DEVICE_GENERIC,
		.properties=INPUT_PROP_DIRECT,
		.id={.bustype=BUS_VIRTUAL,.vendor=0x1234,.product=0x4321,.version=1},
		.output_event=fixture_output,
	};
	if((r=input_set_capability(&fixture->dev,EV_KEY,KEY_A)))return r;
	if((r=input_set_capability(&fixture->dev,EV_KEY,KEY_LEFTCTRL)))return r;
	if((r=input_set_capability(&fixture->dev,EV_LED,LED_CAPSL)))return r;
	if((r=input_set_capability(&fixture->dev,EV_REL,REL_X)))return r;
	if((r=input_set_abs_params(&fixture->dev,ABS_X,0,1023,0,0,10)))return r;
	if((r=input_set_abs_params(&fixture->dev,ABS_Y,0,767,0,0,10)))return r;
	if((r=input_set_abs_params(&fixture->dev,ABS_MT_POSITION_X,0,1023,0,0,10)))return r;
	if((r=input_mt_init_slots(&fixture->dev,2,INPUT_MT_DIRECT)))return r;
	completion_init(&fixture->output_entered,"input-output-entered");
	completion_init(&fixture->output_release,"input-output-release");
	if((r=input_register_device(&fixture->dev)))return r;
	fixture->registered=true;
	fixture->endpoint=input_endpoint_ref(fixture->dev.endpoint);
	if(!fixture->endpoint)return ENOMEM;
	if((r=input_endpoint_record_get(fixture->endpoint,&fixture->record)))return r;
	for(unsigned index=0;index<ARRAY_SIZE(fixture->subscriptions);index++){
		r=input_stream_subscribe(
			fixture->endpoint,index==2?4:16,fixture_wake,&fixture->wakes[index],
			&fixture->subscriptions[index],&fixture->state
		);
		if(r)return r;
	}
	fixture->grabber=(input_handler){
		.match=fixture_match,
		.event=fixture_event,
		.data=fixture,
	};
	if((r=input_register_handler(&fixture->grabber)))return r;
	fixture->handler_registered=true;
	return 0;
}

void input_stream_fixture_reset(input_stream_fixture*fixture){
	for(unsigned index=0;index<ARRAY_SIZE(fixture->subscriptions);index++){
		if(fixture->subscriptions[index])
			input_stream_test_check(input_stream_reset(
				fixture->subscriptions[index],UINT32_MAX,
				&fixture->state)==0,
				"reset independent fixture cursor");
	}
	if(fixture->registered)input_flush_events(&fixture->dev);
}

void input_stream_fixture_destroy(input_stream_fixture*fixture){
	if(fixture->handler_registered)input_unregister_handler(&fixture->grabber);
	for(unsigned index=0;index<ARRAY_SIZE(fixture->subscriptions);index++)
		input_stream_unsubscribe(fixture->subscriptions[index]);
	if(fixture->registered)input_unregister_device(&fixture->dev);
	input_endpoint_put(fixture->endpoint);
}
