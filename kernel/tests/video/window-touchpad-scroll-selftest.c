/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-touchpad-scroll-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/device-private.h"
#include"../../video/window/seat-private.h"

static unsigned window_touchpad_scroll_failures;
/* Timestamp the fixture events carry, for the tap timing. */
static uint64_t window_touchpad_scroll_now;

static int window_touchpad_grab_race_result;

extern void window_input_test_set_before_route_hook(
	void(*hook)(input_dev*device)
);

static void window_touchpad_grab_race_hook(input_dev*device){
	window_touchpad_grab_race_result=window_input_set_touchpad_grab(
		&device->id,true
	);
}

typedef struct window_touchpad_test_output{
	display_device display;
	display_mode mode;
	device dev;
	window_compositor*compositor;
	window_seat*seat;
	void*buffer;
}window_touchpad_test_output;

typedef struct window_touchpad_registered_output{
	display_device display;
	display_mode mode;
	device dev;
	window_device*windowdev;
	void*buffer;
}window_touchpad_registered_output;

static int window_touchpad_test_flush(device*dev,const area*dirty){
	if(unlikely(!dev||!dirty))RET(EINVAL);
	return 0;
}

static const display_ops window_touchpad_test_ops={
	.flush=window_touchpad_test_flush,
};

static display_driver window_touchpad_test_driver={
	.driver={
		.id="window-touchpad-output-test",
		.name="Window touchpad output test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_touchpad_test_ops,
};

static int window_touchpad_registered_flush(device*dev,const area*dirty){
	if(unlikely(!dev||!dirty))RET(EINVAL);
	return 0;
}

static const display_ops window_touchpad_registered_ops={
	.flush=window_touchpad_registered_flush,
};

static display_driver window_touchpad_registered_driver={
	.driver={
		.id="window-touchpad-registered-output-test",
		.name="Window touchpad registered output test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_touchpad_registered_ops,
};

static void window_touchpad_scroll_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	(void)seat;
	(void)event;
	(void)data;
}

static void window_touchpad_scroll_check(bool valid,const char*message){
	if(valid)return;
	window_touchpad_scroll_failures++;
	log_error("FAIL: %s",message);
}

static int window_touchpad_scroll_abs(
	window_seat_source*source,unsigned code,int value
){
	input_event_data event={
		.timestamp_ms=window_touchpad_scroll_now,
		.type=EV_ABS,
		.code=(uint16_t)code,
		.value=value,
	};
	return window_seat_touchpad_route_abs(source,&event);
}

static int window_touchpad_scroll_contact(
	window_seat_source*source,unsigned slot,int tracking_id,int x,int y
){
	int r;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_SLOT,(int)slot))!=0)return r;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_TRACKING_ID,tracking_id))!=0)return r;
	if(tracking_id<0)return 0;
	if((r=window_touchpad_scroll_abs(source,ABS_MT_POSITION_X,x))!=0)return r;
	return window_touchpad_scroll_abs(source,ABS_MT_POSITION_Y,y);
}

static int window_touchpad_scroll_route(
	window_seat*seat,input_dev*device,unsigned type,unsigned code,int value
){
	input_event_data event={
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	return window_seat_route_input(seat,device,&event);
}

static int window_touchpad_test_output_init(
	window_touchpad_test_output*output,size_t width,size_t height
){
	size_t length;
	int r;
	if(unlikely(!output||!width||!height||width>SIZE_MAX/4U||height>SIZE_MAX/(width*4U)))RET(EINVAL);
	memzero(output,sizeof(*output));
	length=width*height*4U;
	if(unlikely(!(output->buffer=zalloc(length))))RET(ENOMEM);
	output->mode=(display_mode){
		.id=0,
		.width=width,
		.height=height,
		.stride=width*4U,
		.buffer_length=length,
		.format=FORMAT_RGBA8888,
	};
	output->dev=(device){
		.driver=&window_touchpad_test_driver.driver,
		.data=&output->display,
	};
	if((r=display_device_init(
		&output->display,&output->dev,output->buffer,length,
		&output->mode,1,0
	))!=0)goto fail;
	if((r=window_compositor_create(&output->dev,&output->compositor))!=0)goto fail_display;
	if((r=window_seat_create(
		output->compositor,window_touchpad_scroll_event,NULL,&output->seat
	))!=0)goto fail_compositor;
	return 0;
	fail_compositor:
	(void)window_compositor_destroy(output->compositor);
	output->compositor=NULL;
	fail_display:
	(void)display_device_unregister(&output->display);
	fail:
	free(output->buffer);
	output->buffer=NULL;
	return r;
}

static void window_touchpad_test_output_destroy(window_touchpad_test_output*output){
	if(!output)return;
	if(output->seat)(void)window_seat_destroy(output->seat);
	if(output->compositor)(void)window_compositor_destroy(output->compositor);
	if(output->display.registered)(void)display_device_unregister(&output->display);
	free(output->buffer);
	memzero(output,sizeof(*output));
}

static int window_touchpad_registered_output_init(
	window_touchpad_registered_output*output
){
	int r;
	if(unlikely(!output))RET(EINVAL);
	memzero(output,sizeof(*output));
	output->mode=(display_mode){
		.id=0,.width=64,.height=48,.stride=256,
		.buffer_length=64U*48U*4U,.format=FORMAT_RGBA8888,
	};
	if(unlikely(!(output->buffer=zalloc(output->mode.buffer_length))))RET(ENOMEM);
	output->dev=(device){
		.id="window-touchpad-registered-output-test",
		.driver=&window_touchpad_registered_driver.driver,
		.data=&output->display,.status=DEVICE_STARTED,
	};
	if((r=display_device_set_identity(
		&output->display,"touchpad:phone-output",
		DISPLAY_ENDPOINT_ROLE_INTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT
	))!=0)goto fail;
	if((r=display_device_init(
		&output->display,&output->dev,output->buffer,
		output->mode.buffer_length,&output->mode,1,0
	))!=0)goto fail;
	output->windowdev=window_device_find(&output->dev);
	if(!output->windowdev){
		r=ENODEV;
		(void)display_device_unregister(&output->display);
		goto fail;
	}
	return 0;
	fail:
	free(output->buffer);
	memzero(output,sizeof(*output));
	return r;
}

static void window_touchpad_registered_output_destroy(
	window_touchpad_registered_output*output
){
	if(!output)return;
	if(output->display.registered)(void)display_device_unregister(&output->display);
	free(output->buffer);
	memzero(output,sizeof(*output));
}

static unsigned window_touchpad_registered_source_count(
	window_seat*seat,input_dev*device
){
	unsigned count=0;
	if(!seat||!device)return 0;
	for(size_t index=0;index<seat->source_capacity;index++){
		window_seat_source*source=&seat->sources[index];
		if(source->used&&source->device==device)count++;
	}
	return count;
}

static int window_touchpad_test_frame(
	window_seat*seat,input_dev*device,int x
){
	int r=window_touchpad_scroll_route(seat,device,EV_ABS,ABS_MT_POSITION_X,x);
	if(!r)r=window_touchpad_scroll_route(seat,device,EV_SYN,SYN_REPORT,0);
	return r;
}

static void window_touchpad_handoff_test(void){
	window_touchpad_test_output*left=calloc(1,sizeof(*left));
	window_touchpad_test_output*right=calloc(1,sizeof(*right));
	window_seat_touchpad_handoff handoff;
	window_seat_state state;
	input_dev*device=calloc(1,sizeof(*device));
	int r;
	if(unlikely(!left||!right||!device)){
		window_touchpad_scroll_check(false,"allocate the cross-output touchpad fixtures");
		free(left);
		free(right);
		free(device);
		return;
	}
	device->kind=INPUT_DEVICE_TOUCHPAD;
	r=window_touchpad_test_output_init(left,100,80);
	if(!r)r=window_touchpad_test_output_init(right,200,120);
	if(!r)r=input_set_abs_params(device,ABS_MT_SLOT,0,0,0,0,0);
	if(!r)r=input_set_abs_params(device,ABS_MT_TRACKING_ID,-1,65535,0,0,0);
	if(!r)r=input_set_abs_params(device,ABS_MT_POSITION_X,0,1000,0,0,10);
	if(!r)r=input_set_abs_params(device,ABS_MT_POSITION_Y,0,1000,0,0,10);
	if(!r)r=window_seat_add_input(left->seat,device);
	if(!r)r=window_seat_add_input(right->seat,device);
	if(!r)r=window_seat_set_pointer_position(left->seat,90,40);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_ABS,ABS_MT_SLOT,0);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_ABS,ABS_MT_TRACKING_ID,30);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_ABS,ABS_MT_POSITION_X,200);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_ABS,ABS_MT_POSITION_Y,500);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_SYN,SYN_REPORT,0);
	if(!r)r=window_touchpad_test_frame(left->seat,device,800);
	window_touchpad_scroll_check(
		r==0&&window_seat_take_touchpad_handoff(left->seat,device,&handoff)&&
		handoff.x==150&&handoff.y==40&&handoff.contacts[0].active&&handoff.contacts[0].tracking_id==30,
		"right-edge touchpad motion preserves overshoot and the active contact"
	);
	if(!r)r=window_seat_accept_touchpad_handoff(right->seat,device,&handoff);
	if(!r)r=window_seat_set_pointer_position(right->seat,50,40);
	if(!r)r=window_touchpad_test_frame(right->seat,device,900);
	window_touchpad_scroll_check(
		r==0&&window_seat_get_state(right->seat,&state)==0&&state.pointer_x==70&&state.pointer_y==40&&
		!window_seat_take_touchpad_handoff(right->seat,device,&handoff),
		"the destination seat continues relative motion from its imported baseline"
	);
	if(!r)r=window_seat_set_pointer_position(right->seat,5,40);
	if(!r)r=window_touchpad_test_frame(right->seat,device,800);
	window_touchpad_scroll_check(
		r==0&&window_seat_take_touchpad_handoff(right->seat,device,&handoff)&&handoff.x==-15,
		"left-edge touchpad motion preserves negative overshoot"
	);
	if(!r)r=window_seat_accept_touchpad_handoff(left->seat,device,&handoff);
	if(!r)r=window_seat_set_pointer_position(left->seat,85,40);
	if(!r)r=window_touchpad_test_frame(left->seat,device,700);
	window_touchpad_scroll_check(
		r==0&&window_seat_get_state(left->seat,&state)==0&&state.pointer_x==75&&state.pointer_y==40,
		"a reverse handoff rebuilds the source output baseline"
	);
	if(!r)r=window_seat_set_pointer_position(left->seat,2,40);
	if(!r)r=window_touchpad_test_frame(left->seat,device,100);
	window_touchpad_scroll_check(
		r==0&&window_seat_take_touchpad_handoff(left->seat,device,&handoff)&&handoff.x<0&&
		window_seat_accept_touchpad_handoff(left->seat,device,&handoff)==0,
		"a missing adjacent output can reimport the active gesture into the original seat"
	);
	if(!r)r=window_touchpad_test_frame(left->seat,device,200);
	window_touchpad_scroll_check(
		r==0&&window_seat_get_state(left->seat,&state)==0&&state.pointer_x==10,
		"same-output reimport preserves motion after boundary clamping"
	);
	if(!r)r=window_seat_set_pointer_position(left->seat,90,40);
	if(!r)r=window_touchpad_test_frame(left->seat,device,900);
	if(!r)r=window_touchpad_scroll_route(left->seat,device,EV_SYN,SYN_DROPPED,0);
	window_touchpad_scroll_check(
		r==0&&!window_seat_take_touchpad_handoff(left->seat,device,&handoff),
		"SYN_DROPPED clears a pending boundary handoff"
	);
	window_touchpad_test_output_destroy(right);
	window_touchpad_test_output_destroy(left);
	free(right);
	free(left);
	free(device);
}

static void window_touchpad_grab_test(void){
	input_dev*device=calloc(1,sizeof(*device));
	input_event_data event;
	int r;
	size_t count;
	if(!device){
		window_touchpad_scroll_check(false,"the touchpad grab fixture allocates its input device");
		return;
	}
	device->name="window-touchpad-grab-selftest";
	device->id=(input_id){
		.bustype=BUS_VIRTUAL,.vendor=0x4155,.product=0x4752,.version=1,
	};
	device->kind=INPUT_DEVICE_TOUCHPAD;
	if(input_set_capability(device,EV_REL,REL_X)!=0||
		input_set_capability(device,EV_SYN,SYN_REPORT)!=0){
		window_touchpad_scroll_check(false,"the touchpad grab fixture exposes relative input");
		free(device);
		return;
	}
	r=input_register_device(device);
	window_touchpad_scroll_check(r==0,"the touchpad grab fixture registers with the window input handler");
	if(!r)r=window_input_set_touchpad_grab(&device->id,true);
	window_touchpad_scroll_check(
		r==0,"touchpad mode detaches the source from every phone window seat"
	);
	input_event(device,EV_REL,REL_X,4);
	count=input_fetch_events(device,&event,1);
	window_touchpad_scroll_check(
		count==1&&event.code==REL_X&&event.value==4,
		"detaching the phone seat keeps the shell evdev stream alive"
	);
	if(!r)r=input_unregister_device(device);
	window_touchpad_scroll_check(
		r==0&&!device->registered,
		"unplugging a grabbed touchpad unregisters it without leaving a stale grab"
	);
	if(!r)r=input_register_device(device);
	window_touchpad_scroll_check(
		r==0&&device->registered,
		"reconnecting the touchpad creates a fresh input endpoint"
	);
	if(!r)r=window_input_set_touchpad_grab(&device->id,true);
	if(!r)r=window_input_set_touchpad_grab(&device->id,false);
	window_touchpad_scroll_check(
		r==0,
		"the reconnected touchpad can detach and restore its phone route"
	);
	if(device->registered)window_touchpad_scroll_check(
		input_unregister_device(device)==0,
		"the reconnected touchpad unregisters cleanly"
	);
	free(device);
}

static void window_touchpad_registered_grab_test(void){
	window_touchpad_registered_output output;
	input_dev*device=calloc(1,sizeof(*device));
	input_event_data event={
		.type=EV_REL,.code=REL_X,.value=6,
	};
	input_event_data queued;
	const unsigned source_id=0x4753U;
	size_t count;
	int r;

	r=window_touchpad_registered_output_init(&output);
	window_touchpad_scroll_check(
		r==0&&output.windowdev&&output.windowdev->seat,
		"register a real synthetic phone output and seat for touchpad routing"
	);
	if(r||!output.windowdev||!output.windowdev->seat){
		free(device);
		window_touchpad_registered_output_destroy(&output);
		return;
	}
	if(!device){
		window_touchpad_scroll_check(false,"allocate the registered touchpad fixture");
		window_touchpad_registered_output_destroy(&output);
		return;
	}
	device->name="window-touchpad-registered-input-test";
	device->id=(input_id){
		.bustype=BUS_VIRTUAL,.vendor=0x4155,.product=source_id,.version=1,
	};
	device->kind=INPUT_DEVICE_TOUCHPAD;
	if(input_set_capability(device,EV_REL,REL_X)!=0||
		input_set_capability(device,EV_SYN,SYN_REPORT)!=0)
		r=EINVAL;
	if(!r)r=input_register_device(device);
	window_touchpad_scroll_check(
		r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==1,
		"the production input handler attaches the touchpad to the phone seat"
	);
	window_touchpad_grab_race_result=ENOENT;
	window_input_test_set_before_route_hook(window_touchpad_grab_race_hook);
	input_event(device,EV_REL,REL_X,event.value);
	input_event(device,EV_SYN,SYN_REPORT,0);
	for(unsigned wait=0;window_touchpad_grab_race_result==ENOENT&&wait<100;wait++)
		task_yield();
	window_input_test_set_before_route_hook(NULL);
	window_touchpad_scroll_check(
		window_touchpad_grab_race_result==0&&
		window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
		"a grab racing a dequeued frame suppresses its later phone-seat delivery"
	);
	input_event(device,EV_REL,REL_X,event.value);
	input_event(device,EV_SYN,SYN_REPORT,0);
	if(!r)r=window_input_set_touchpad_grab(&device->id,true);
	task_yield();
	task_yield();
	window_touchpad_scroll_check(
		r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
		"touchpad mode removes the source and drops a frame queued before the grab"
	);
	input_event(device,EV_REL,REL_X,event.value);
	count=input_fetch_events(device,&queued,1);
	window_touchpad_scroll_check(
		count==1&&queued.type==EV_REL&&queued.code==REL_X&&queued.value==event.value&&
		window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
		"a grabbed touchpad keeps its evdev stream readable"
	);
	if(device->registered)r=input_unregister_device(device);
	window_touchpad_scroll_check(
		r==0&&!device->registered&&
		window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
		"disconnecting a grabbed touchpad removes its phone-seat source"
	);
	if(!r)r=input_register_device(device);
	window_touchpad_scroll_check(
		r==0&&device->registered&&
		window_touchpad_registered_source_count(output.windowdev->seat,device)==1,
		"reopening the touchpad recreates one phone-seat source"
	);
	if(!r)r=window_input_set_touchpad_grab(&device->id,true);
	if(!r)r=window_input_set_touchpad_grab(&device->id,false);
	window_touchpad_scroll_check(
		r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==1&&
		window_seat_route_input(output.windowdev->seat,device,&event)==0,
		"leaving touchpad mode restores the reopened source to the phone seat"
	);
	{
		static const int stranger;
		window_client*client=NULL;
		window_request request={.device=output.windowdev};
		if(!r)r=window_client_create(output.windowdev,1,0,0,0,0,AUX_ROLE_NONE,NULL,&client);
		request.client=client;
		if(!r)r=window_method_manager_claim(&request);
		if(!r)r=window_input_set_touchpad_grab_owned(&device->id,true,client);
		window_input_release_touchpads(&stranger);
		window_touchpad_scroll_check(
			r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
			"a grab is let go with its owner alone"
		);
		if(!r)r=window_method_manager_release(&request);
		window_touchpad_scroll_check(
			r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==1,
			"a manager which gives up leaves no touchpad grabbed"
		);
		if(!r)r=window_method_manager_claim(&request);
		if(!r)r=window_input_set_touchpad_grab_owned(&device->id,true,client);
		{
			window_client*other=NULL;
			if(!r)r=window_client_create(output.windowdev,1,0,0,0,0,AUX_ROLE_NONE,NULL,&other);
			window_touchpad_scroll_check(
				r==0&&window_input_set_touchpad_grab_owned(&device->id,true,other)==EBUSY&&
				window_input_set_touchpad_grab_owned(&device->id,false,other)==EBUSY&&
				window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
				"another client neither takes over a grab nor lets it go"
			);
			if(!r)r=window_input_set_touchpad_grab_owned(&device->id,false,client);
			if(!r)r=window_input_set_touchpad_grab_owned(&device->id,true,other);
			window_touchpad_scroll_check(
				r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==0,
				"a grab its owner let go is there for the next client"
			);
			if(!r)r=window_input_set_touchpad_grab_owned(&device->id,false,other);
			if(other)window_client_close(other);
		}
		if(!r)r=window_input_set_touchpad_grab_owned(&device->id,true,client);
		if(client)window_client_close(client);
		window_touchpad_scroll_check(
			r==0&&window_touchpad_registered_source_count(output.windowdev->seat,device)==1,
			"nor does one which closes"
		);
	}
	if(device->registered)(void)input_unregister_device(device);
	free(device);
	window_touchpad_registered_output_destroy(&output);
}

static int window_touchpad_scroll_selftest(void){
	input_dev*touchpad=calloc(1,sizeof(*touchpad));
	input_dev*routed=calloc(1,sizeof(*routed));
	window_seat_source*source=calloc(1,sizeof(*source));
	window_compositor*compositor=calloc(1,sizeof(*compositor));
	window_seat*seat=NULL;
	window_seat_touchpad_motion motion={0};
	bool suppress;
	int r;

	window_touchpad_scroll_failures=0;
	if(unlikely(!touchpad||!routed||!source||!compositor)){
		window_touchpad_scroll_check(false,"allocate the touchpad scrolling fixtures");
		free(touchpad);
		free(routed);
		free(source);
		free(compositor);
		return ENOMEM;
	}
	touchpad->kind=INPUT_DEVICE_TOUCHPAD;
	routed->kind=INPUT_DEVICE_TOUCHPAD;
	source->device=touchpad;
	source->touchpad_multitouch=true;
	touchpad->absinfo[ABS_MT_POSITION_X]=(input_absinfo){.minimum=0,.maximum=1000,.resolution=10};
	touchpad->absinfo[ABS_MT_POSITION_Y]=(input_absinfo){.minimum=0,.maximum=1000,.resolution=10};
	window_seat_touchpad_reset(source);
	r=window_touchpad_scroll_contact(source,0,10,100,100);
	if(!r)r=window_touchpad_scroll_contact(source,1,11,200,200);
	suppress=window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"the first two-contact frame establishes a scroll baseline"
	);
	r=window_touchpad_scroll_contact(source,0,10,140,180);
	if(!r)r=window_touchpad_scroll_contact(source,1,11,240,280);
	suppress=window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&motion.vertical.type==EV_REL&&motion.vertical.code==REL_WHEEL_HI_RES&&motion.vertical.value==480&&
		motion.horizontal.type==EV_REL&&motion.horizontal.code==REL_HWHEEL_HI_RES&&motion.horizontal.value==-240,
		"two-contact centroid motion scrolls the content along with the fingers"
	);
	r=window_touchpad_scroll_contact(source,1,-1,0,0);
	suppress=window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"lifting one finger suppresses the transition frame without emitting stale motion"
	);
	r=window_touchpad_scroll_contact(source,0,10,180,220);
	window_touchpad_scroll_check(
		r==0&&window_seat_touchpad_frame(source,1001,1001,&motion)&&
		motion.dx==40&&motion.dy==40&&motion.pointer.type==EV_REL&&motion.pointer.code==REL_Y,
		"single-contact motion resumes as relative pointer movement without an absolute jump"
	);
	r=window_touchpad_scroll_contact(source,1,11,240,280);
	if(!r)r=window_touchpad_scroll_contact(source,2,12,340,380);
	suppress=window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"three-contact frames remain isolated from pointer motion without becoming scroll gestures"
	);
	r=window_touchpad_scroll_contact(source,2,-1,0,0);
	suppress=window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&suppress&&!motion.vertical.value&&!motion.horizontal.value&&!motion.dx&&!motion.dy,
		"returning from three contacts to two establishes a fresh scroll baseline"
	);
	window_seat_touchpad_reset(source);
	window_touchpad_scroll_check(
		!source->touchpad_scroll_active&&!source->touches[0].active&&!source->touches[1].active&&
		source->touches[0].tracking_id==-1&&source->touches[1].tracking_id==-1,
		"touchpad reset clears gesture and contact state after a dropped frame"
	);
	window_touchpad_scroll_check(
		window_touchpad_scroll_abs(source,ABS_MT_SLOT,INPUT_MT_MAX_SLOTS)==ERANGE,
		"an out-of-range multitouch slot is rejected"
	);
	window_touchpad_scroll_check(
		window_touchpad_scroll_abs(source,ABS_PRESSURE,1)==ENOENT,
		"unrelated absolute axes remain available to the normal pointer path"
	);
	window_seat_touchpad_reset(source);
	window_touchpad_scroll_now=1000;
	r=window_touchpad_scroll_contact(source,0,30,500,500);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_now=1060;
	if(!r)r=window_touchpad_scroll_contact(source,0,30,505,503);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_now=1080;
	if(!r)r=window_touchpad_scroll_contact(source,0,-1,0,0);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&motion.tap.type==EV_KEY&&motion.tap.code==BTN_LEFT&&motion.tap.value==1,
		"a short one-finger touch that stays put clicks the left button"
	);
	window_touchpad_scroll_now=2000;
	r=window_touchpad_scroll_contact(source,0,31,400,400);
	if(!r)r=window_touchpad_scroll_contact(source,1,32,600,420);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_now=2120;
	if(!r)r=window_touchpad_scroll_contact(source,0,-1,0,0);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	if(!r)r=window_touchpad_scroll_contact(source,1,-1,0,0);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(
		r==0&&motion.tap.code==BTN_RIGHT,
		"a short two-finger touch clicks the right button"
	);
	window_touchpad_scroll_now=3000;
	r=window_touchpad_scroll_contact(source,0,33,500,500);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_now=3050;
	if(!r)r=window_touchpad_scroll_contact(source,0,33,540,500);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	if(!r)r=window_touchpad_scroll_contact(source,0,-1,0,0);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(r==0&&!motion.tap.code,"a touch that moves past the tap distance does not click");
	window_touchpad_scroll_now=4000;
	r=window_touchpad_scroll_contact(source,0,34,500,500);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_now=4400;
	if(!r)r=window_touchpad_scroll_contact(source,0,-1,0,0);
	(void)window_seat_touchpad_frame(source,1001,1001,&motion);
	window_touchpad_scroll_check(r==0&&!motion.tap.code,"a touch held past the tap time does not click");
	window_touchpad_scroll_now=0;
	spinlock_init(&compositor->lock);
	compositor->registered=true;
	r=input_set_abs_params(routed,ABS_MT_SLOT,0,1,0,0,0);
	if(!r)r=input_set_abs_params(routed,ABS_MT_TRACKING_ID,-1,65535,0,0,0);
	if(!r)r=input_set_abs_params(routed,ABS_MT_POSITION_X,0,1000,0,0,10);
	if(!r)r=input_set_abs_params(routed,ABS_MT_POSITION_Y,0,1000,0,0,10);
	if(!r)r=window_seat_create(compositor,window_touchpad_scroll_event,NULL,&seat);
	if(!r)r=window_seat_add_input(seat,routed);
	if(!r)r=window_touchpad_scroll_route(seat,routed,EV_ABS,ABS_MT_SLOT,0);
	if(!r)r=window_touchpad_scroll_route(seat,routed,EV_ABS,ABS_MT_TRACKING_ID,20);
	if(!r)r=window_touchpad_scroll_route(seat,routed,EV_ABS,ABS_MT_POSITION_X,300);
	if(!r)r=window_touchpad_scroll_route(seat,routed,EV_ABS,ABS_MT_POSITION_Y,400);
	window_touchpad_scroll_check(
		r==0&&seat&&seat->sources[0].touchpad_multitouch&&seat->sources[0].touches[0].active,
		"the seat classifies and tracks a pointer-class multitouch touchpad"
	);
	if(!r)r=window_touchpad_scroll_route(seat,routed,EV_SYN,SYN_DROPPED,0);
	window_touchpad_scroll_check(
		r==0&&seat&&!seat->sources[0].touches[0].active&&
		seat->sources[0].touches[0].tracking_id==-1&&!seat->sources[0].touchpad_scroll_active,
		"SYN_DROPPED clears touchpad contacts through the real seat route"
	);
	if(seat)window_touchpad_scroll_check(
		window_seat_destroy(seat)==0,
		"the touchpad integration test seat is released"
	);
	window_touchpad_handoff_test();
	window_touchpad_grab_test();
	window_touchpad_registered_grab_test();
	free(compositor);
	free(source);
	free(routed);
	free(touchpad);
	return window_touchpad_scroll_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_touchpad_scroll,"window-touchpad-scroll","window touchpad scrolling self test",
	window_touchpad_scroll_selftest,SELFTEST_DEFAULT
);
