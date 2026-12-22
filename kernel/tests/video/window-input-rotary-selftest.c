/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-input-rotary-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"

typedef struct window_input_rotary_output{
	display_device display;
	display_mode mode;
	device dev;
	window_device*windowdev;
	window*window;
	window_client client;
	uint8_t*pixels;
	uint32_t window_id;
}window_input_rotary_output;

static unsigned window_input_rotary_failures;

static int window_input_rotary_flush(device*dev,const area*dirty){
	(void)dev,(void)dirty;
	return 0;
}

static const display_ops window_input_rotary_ops={
	.flush=window_input_rotary_flush,
};

static display_driver window_input_rotary_driver={
	.driver={
		.id="window-input-rotary-selftest",
		.name="Window input rotary self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_input_rotary_ops,
};

static void window_input_rotary_check(bool valid,const char*message){
	if(valid)return;
	window_input_rotary_failures++;
	log_error("FAIL: %s",message);
}

static void window_input_rotary_clear(window_client*client){
	uintn_t flags;
	if(!client)return;
	flags=spinlock_lock_irqsave(&client->event_lock);
	client->event_tail=0;
	client->event_count=0;
	client->event_overflow=false;
	spinlock_unlock_irqrestore(&client->event_lock,flags);
}

static unsigned window_input_rotary_count(
	window_client*client,uint32_t type,uint16_t code
){
	unsigned count=0;
	uintn_t flags;
	if(!client)return 0;
	flags=spinlock_lock_irqsave(&client->event_lock);
	for(unsigned index=0;index<client->event_count;index++){
		unsigned at=(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE;
		struct window_event*event=&client->events[at];
		if(event->type==type&&(!code||event->input.input_code==code))count++;
	}
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	return count;
}

static struct window_event*window_input_rotary_find(
	window_client*client,uint32_t type,uint16_t code
){
	if(!client)return NULL;
	for(unsigned index=0;index<client->event_count;index++){
		unsigned at=(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE;
		struct window_event*event=&client->events[at];
		if(event->type==type&&(!code||event->input.input_code==code))return event;
	}
	return NULL;
}

static void window_input_rotary_link_client(window_input_rotary_output*output){
	window_device*windowdev=output->windowdev;
	uintn_t flags;
	window_client_init(&output->client,windowdev);
	output->client.window_id=output->window_id;
	output->client.has_window=true;
	output->client.listed=true;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	output->client.next=windowdev->clients;
	windowdev->clients=&output->client;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
}

static void window_input_rotary_unlink_client(window_input_rotary_output*output){
	window_device*windowdev=output?output->windowdev:NULL;
	window_client**entry;
	uintn_t flags;
	if(!windowdev)return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	for(entry=&windowdev->clients;*entry&&*entry!=&output->client;entry=&(*entry)->next);
	if(*entry)*entry=output->client.next;
	output->client.next=NULL;
	output->client.has_window=false;
	output->client.listed=false;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	cancel_work_sync(&output->client.event_work);
}

static int window_input_rotary_output_init(
	window_input_rotary_output*output,uint32_t id
){
	window_desktop*desktop=NULL;
	window_config config={
		.id=id,
		.width=16,
		.height=8,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	int r;
	if(unlikely(!output))return EINVAL;
	memzero(output,sizeof(*output));
	output->window_id=id;
	output->mode=(display_mode){
		.id=0,
		.width=16,
		.height=8,
		.stride=64,
		.buffer_length=16*8*4,
		.format=FORMAT_RGBA8888,
	};
	if(unlikely(!(output->pixels=zalloc(output->mode.buffer_length))))return ENOMEM;
	output->dev=(device){
		.driver=&window_input_rotary_driver.driver,
		.data=&output->display,
		.status=DEVICE_STARTED,
	};
	r=display_device_init(
		&output->display,&output->dev,output->pixels,
		output->mode.buffer_length,&output->mode,1,0
	);
	if(r)goto fail_pixels;
	output->windowdev=window_device_acquire_display(&output->dev);
	if(!output->windowdev){
		r=ENODEV;
		goto fail_display;
	}
	if((r=window_compositor_active_desktop(output->windowdev->compositor,&desktop))!=0)
		goto fail_output;
	r=window_create_on_desktop(desktop,&config,&output->window);
	/* A held desktop would refuse compositor teardown and pin the output. */
	window_desktop_put(desktop);
	if(r)goto fail_output;
	window_input_rotary_link_client(output);
	output->client.win=output->window;
	if((r=window_compositor_commit(output->windowdev->compositor))!=0)goto fail_client;
	return 0;
fail_client:
	window_input_rotary_unlink_client(output);
	output->client.win=NULL;
	(void)window_destroy(output->window);
	output->window=NULL;
fail_output:
	window_device_release_output(output->windowdev);
	output->windowdev=NULL;
fail_display:
	/* The destroy path retries the removal and releases the storage. */
	return r;
fail_pixels:
	free(output->pixels);
	output->pixels=NULL;
	return r;
}

static bool window_input_rotary_output_destroy(window_input_rotary_output*output){
	if(!output)return true;
	if(output->windowdev){
		window_input_rotary_unlink_client(output);
		output->client.win=NULL;
	}
	if(output->window){
		(void)window_destroy(output->window);
		output->window=NULL;
	}
	if(output->windowdev){
		(void)window_compositor_commit(output->windowdev->compositor);
		window_device_release_output(output->windowdev);
		output->windowdev=NULL;
	}
	if(output->display.registered){
		int r;
		for(unsigned i=0;(r=display_device_unregister(&output->display))==EBUSY&&i<5000;i++)task_msleep(1);
		window_input_rotary_check(!r,"the output unregisters before its storage is released");
		/* The published endpoint still points here, so keep the storage. */
		if(r)return false;
	}
	free(output->pixels);
	memzero(output,sizeof(*output));
	return true;
}

static void window_input_rotary_report_rel(input_dev*device,unsigned code,int value){
	input_report_rel(device,code,value);
}

static void window_input_rotary_report_abs(input_dev*device,int value){
	input_report_abs(device,ABS_RUDDER,value);
	input_sync(device);
}

static bool window_input_rotary_ready(window_client*client,uint32_t type,uint16_t code){
	return window_input_rotary_count(client,type,code)!=0;
}

static int window_input_rotary_selftest(void){
	window_input_rotary_output*pointer_output=NULL,*focus_output=NULL;
	input_dev*device=NULL;
	struct window_event*event;
	ipcbus_kchannel*pointer_events=NULL,*focus_events=NULL;
	int r=0;
	window_input_rotary_failures=0;
	pointer_output=calloc(1,sizeof(*pointer_output));
	focus_output=calloc(1,sizeof(*focus_output));
	device=calloc(1,sizeof(*device));
	if(!pointer_output||!focus_output||!device){
		r=ENOMEM;
		goto out;
	}
	device->name="window-input-rotary-source";
	device->kind=INPUT_DEVICE_MOUSE;
	device->properties=INPUT_PROP_POINTER;
	if((r=window_input_rotary_output_init(pointer_output,901))!=0)goto out;
	if((r=window_input_rotary_output_init(focus_output,902))!=0)goto out;
	pointer_events=pointer_output->windowdev->events;
	focus_events=focus_output->windowdev->events;
	pointer_output->windowdev->events=NULL;
	focus_output->windowdev->events=NULL;
	window_input_focus_changed(focus_output->windowdev,true);
	window_input_rotary_check(
		window_seat_set_keyboard_focus(
			focus_output->windowdev->seat,focus_output->window
		)==0,
		"the focus output accepts keyboard focus before input registration"
	);
	window_input_rotary_check(
		input_set_capability(device,EV_REL,REL_X)==0&&
		input_set_capability(device,EV_REL,REL_Y)==0&&
		input_set_capability(device,EV_REL,REL_WHEEL)==0&&
		input_set_capability(device,EV_REL,REL_DIAL)==0&&
		input_set_abs_params(device,ABS_RUDDER,0,127,0,0,0)==0,
		"the mixed source exposes relative pointer, relative dial, and absolute dial axes"
	);
	if(!window_input_rotary_failures)r=input_register_device(device);
	window_input_rotary_check(!r,"the mixed source registers with the input handler");
	if(!r)r=window_input_bind_output(device,pointer_output->windowdev->index);
	window_input_rotary_check(!r,"the pointer source binds to its pointer output");
	if(!r)r=window_seat_set_pointer_position(pointer_output->windowdev->seat,2,2);
	window_input_rotary_check(!r,"the pointer output accepts the initial pointer position");
	window_input_rotary_clear(&pointer_output->client);
	window_input_rotary_clear(&focus_output->client);
	if(!r){
		window_input_rotary_report_rel(device,REL_X,1);
		window_input_rotary_report_rel(device,REL_WHEEL,1);
		window_input_rotary_report_rel(device,REL_DIAL,2);
		input_sync(device);
		selftest_wait_while_state(
			!window_input_rotary_ready(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL),
			"mixed pointer and dial frame reaches the focused output"
		){
			task_msleep(1);
		}
		event=window_input_rotary_find(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL);
		window_input_rotary_check(
			window_input_rotary_count(&pointer_output->client,WINDOW_EVENT_POINTER_AXIS,REL_WHEEL)==1&&
			!window_input_rotary_count(&pointer_output->client,WINDOW_EVENT_ROTARY,REL_DIAL)&&
			window_input_rotary_count(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL)==1&&
			!window_input_rotary_count(&focus_output->client,WINDOW_EVENT_POINTER_AXIS,REL_WHEEL)&&
			event&&event->input.input_value==2,
			"a mixed frame keeps pointer axis events on the pointer output and dial on focus"
		);
	}
	window_input_rotary_clear(&pointer_output->client);
	window_input_rotary_clear(&focus_output->client);
	if(!r){
		window_input_rotary_report_rel(device,REL_DIAL,1);
		input_sync(device);
		selftest_wait_while_state(
			!window_input_rotary_ready(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL),
			"a pure dial frame reaches focus without claiming a pointer output"
		){
			task_msleep(1);
		}
		window_input_rotary_check(
			window_input_rotary_count(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL)==1&&
			!window_input_rotary_count(&pointer_output->client,WINDOW_EVENT_POINTER_AXIS,REL_WHEEL),
			"a pure dial frame does not create a pointer target"
		);
	}
	window_input_rotary_clear(&pointer_output->client);
	window_input_rotary_clear(&focus_output->client);
	if(!r){
		window_input_rotary_report_abs(device,10);
		window_input_rotary_report_abs(device,20);
		selftest_wait_while_state(
			!window_input_rotary_ready(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL),
			"absolute dial samples reach the focused window"
		){
			task_msleep(1);
		}
		event=window_input_rotary_find(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL);
		window_input_rotary_check(
			window_input_rotary_count(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL)==1&&
			event&&event->input.input_value==10,
			"absolute dial movement is converted to one focused rotary event"
		);
	}
	window_input_rotary_clear(&pointer_output->client);
	window_input_rotary_clear(&focus_output->client);
	if(!r){
		window_input_focus_changed(pointer_output->windowdev,true);
		window_input_rotary_check(
			window_seat_set_keyboard_focus(
				pointer_output->windowdev->seat,pointer_output->window
			)==0,
			"switching focus to the pointer output succeeds"
		);
		window_input_rotary_report_abs(device,30);
		task_msleep(20);
		window_input_rotary_clear(&pointer_output->client);
		window_input_rotary_clear(&focus_output->client);
		window_input_focus_changed(focus_output->windowdev,true);
		window_input_rotary_check(
			window_seat_set_keyboard_focus(
				focus_output->windowdev->seat,focus_output->window
			)==0,
			"returning focus to the original output succeeds"
		);
		window_input_rotary_report_abs(device,31);
		task_msleep(20);
		bool baseline_ok=
			!window_input_rotary_count(&pointer_output->client,WINDOW_EVENT_ROTARY,REL_DIAL)&&
			!window_input_rotary_count(&focus_output->client,WINDOW_EVENT_ROTARY,REL_DIAL);
		window_input_rotary_check(baseline_ok,
			"the first absolute Dial sample after returning focus is not stale motion");
		if(baseline_ok)log_debug(
			"window-input-rotary: cross-output absolute baseline passed"
		);
	}
out:
	if(device&&device->registered)(void)input_unregister_device(device);
	if(pointer_output&&pointer_output->windowdev)pointer_output->windowdev->events=pointer_events;
	if(focus_output&&focus_output->windowdev)focus_output->windowdev->events=focus_events;
	if(window_input_rotary_output_destroy(focus_output))free(focus_output);
	if(window_input_rotary_output_destroy(pointer_output))free(pointer_output);
	free(device);
	return window_input_rotary_failures?EIO:r;
}

REGISTER_DRIVER_SELFTEST(
	window_input_rotary,"window-input-rotary",
	"Mixed pointer and rotary input reaches the correct windows",
	window_input_rotary_selftest,SELFTEST_DEFAULT
);
