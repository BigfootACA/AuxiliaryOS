/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "evdev-test"
#include<defines.h>
#include<errno.h>
#include<irqflags.h>
#include<limits.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include"../../drivers/interaction/input/core/evdev-private.h"

static size_t evdev_test_passed,evdev_test_failed;

static void evdev_test_check(bool result,const char*message){
	if(result){
		evdev_test_passed++;
		log_debug("pass: %s",message);
	}else{
		evdev_test_failed++;
		log_error("FAIL: %s",message);
	}
}

static evdev_event evdev_test_event(unsigned type,unsigned code,int value){
	return (evdev_event){
		.tv_sec=1,
		.tv_usec=2,
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
}

static void evdev_test_packet_queues(void){
	evdev_client*first=zalloc(sizeof(*first));
	evdev_client*second=zalloc(sizeof(*second));
	evdev_event event,events[4];
	size_t count;
	if(!first||!second){
		evdev_test_check(false,"allocate independent evdev clients");
		free(first);
		free(second);
		return;
	}
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_test_check(
		!evdev_client_queue_locked(first,&event)&&
		!evdev_client_queue_locked(second,&event),
		"hold partial packets until SYN_REPORT"
	);
	evdev_test_check(
		evdev_client_read_locked(first,events,ARRAYLEN(events))==0,
		"do not read an incomplete packet"
	);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_test_check(
		evdev_client_queue_locked(first,&event)&&
		evdev_client_queue_locked(second,&event),
		"publish a complete packet to every open client"
	);
	count=evdev_client_read_locked(first,events,ARRAYLEN(events));
	evdev_test_check(
		count==2&&events[0].type==EV_KEY&&events[1].code==SYN_REPORT,
		"read one client's complete packet"
	);
	count=evdev_client_read_locked(second,events,ARRAYLEN(events));
	evdev_test_check(
		count==2&&events[0].code==KEY_A,
		"keep a second client's queue independent"
	);
	free(first);
	free(second);
}

static void evdev_test_overflow(void){
	evdev_client*client=zalloc(sizeof(*client));
	evdev_event event,events[4];
	size_t count;
	if(!client){
		evdev_test_check(false,"allocate an overflowing evdev client");
		return;
	}
	for(unsigned index=0;index<=EVDEV_CLIENT_QUEUE_LEN;index++){
		event=evdev_test_event(EV_KEY,KEY_A,(int)index);
		evdev_client_queue_locked(client,&event);
	}
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_test_check(evdev_client_queue_locked(client,&event),"publish an overflow recovery packet");
	count=evdev_client_read_locked(client,events,ARRAYLEN(events));
	evdev_test_check(
		count==3&&events[0].type==EV_SYN&&events[0].code==SYN_DROPPED&&
		events[1].value==(int)EVDEV_CLIENT_QUEUE_LEN&&events[2].code==SYN_REPORT&&
		client->dropped_events==1,
		"replace an overflowing stream with SYN_DROPPED and the newest event"
	);
	free(client);
}

static void evdev_test_state_flush(void){
	evdev_client*client=zalloc(sizeof(*client));
	evdev_event event,events[4];
	size_t count;
	if(!client){
		evdev_test_check(false,"allocate an evdev state client");
		return;
	}
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		evdev_client_read_locked(client,events,ARRAYLEN(events))==0&&client->count==0,
		"remove stale state events and their empty report frame"
	);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	count=evdev_client_read_locked(client,events,1);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		count==1&&events[0].type==EV_KEY&&
		evdev_client_read_locked(client,events,ARRAYLEN(events))==1&&
		events[0].type==EV_SYN&&events[0].code==SYN_REPORT,
		"preserve a leading report delimiter after a partial read"
	);
	event=evdev_test_event(EV_REL,REL_X,7);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	count=evdev_client_read_locked(client,events,1);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		count==1&&events[0].type==EV_REL&&client->count==1&&client->ready_count==1&&
		evdev_client_read_locked(client,events,ARRAY_SIZE(events))==1&&
		events[0].type==EV_SYN&&events[0].code==SYN_REPORT,
		"finish a partially read frame when every remaining payload event is flushed"
	);
	client->tail=EVDEV_CLIENT_QUEUE_LEN-2;
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_REL,REL_X,8);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_REL,REL_Y,9);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		client->count==3&&client->ready_count==2&&
		evdev_client_read_locked(client,events,ARRAY_SIZE(events))==2&&
		events[0].type==EV_REL&&events[0].code==REL_X&&events[0].value==8&&
		events[1].type==EV_SYN&&events[1].code==SYN_REPORT&&client->count==1&&!client->ready_count,
		"compact wrapped mixed frames without publishing a retained incomplete tail"
	);
	evdev_test_check(
		evdev_client_read_locked(client,events,ARRAY_SIZE(events))==0,
		"compaction keeps the last partial frame unreadable"
	);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_test_check(
		evdev_client_queue_locked(client,&event)&&evdev_client_read_locked(client,events,ARRAY_SIZE(events))==2&&
		events[0].type==EV_REL&&events[0].code==REL_Y&&events[0].value==9&&events[1].code==SYN_REPORT,
		"the next real report publishes the preserved partial frame in order"
	);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_REL,REL_X,10);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		client->count==1&&!client->ready_count&&evdev_client_read_locked(client,events,ARRAY_SIZE(events))==0,
		"removing the only completed frame clears readiness despite a retained partial event"
	);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_SYN);
	evdev_test_check(
		client->count==2&&client->ready_count==2&&evdev_client_read_locked(client,events,ARRAY_SIZE(events))==2&&
		events[0].value==10&&events[1].code==SYN_REPORT,
		"synchronization events cannot be removed by a state-type flush"
	);
	event=evdev_test_event(EV_SYN,SYN_DROPPED,0);
	evdev_client_queue_dropped_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,0);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		client->count==2&&client->ready_count==2&&evdev_client_read_locked(client,events,ARRAY_SIZE(events))==2&&
		events[0].type==EV_SYN&&events[0].code==SYN_DROPPED&&events[1].code==SYN_REPORT&&!client->frame_started,
		"state filtering preserves the complete resync marker while removing a subsequent empty frame"
	);
	event=evdev_test_event(EV_REL,REL_X,12);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_read_locked(client,events,1);
	evdev_test_check(client->frame_started,"partial read records its consumed frame prefix");
	for(unsigned index=0;index<EVDEV_CLIENT_QUEUE_LEN-1;index++){
		event=evdev_test_event(EV_KEY,KEY_A,(int)index);
		evdev_client_queue_locked(client,&event);
	}
	evdev_test_check(!client->frame_started&&client->count==2&&!client->ready_count,"overflow abandons the old partial-read frame cursor");
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(client,&event);
	evdev_client_flush_type_locked(client,EV_KEY);
	evdev_test_check(
		evdev_client_read_locked(client,events,ARRAY_SIZE(events))==2&&events[0].code==SYN_DROPPED&&
		events[1].code==SYN_REPORT&&!client->count&&!client->ready_count&&!client->frame_started,
		"overflow resync clears prefix state at its new report boundary"
	);
	free(client);
}

static void evdev_test_masks(void){
	evdev_client client={0};
	evdev_event event,events[4];
	uint64_t keymask[INPUT_BITMAP_WORDS(KEY_MAX)]={0};
	uint64_t typemask[INPUT_BITMAP_WORDS(EV_MAX)]={0};
	size_t count;
	keymask[KEY_ENTER/64U]|=BIT(KEY_ENTER%64U);
	client.masks[EV_KEY]=keymask;
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_test_check(!evdev_client_queue_locked(&client,&event),"filter a masked key code");
	event=evdev_test_event(EV_KEY,KEY_ENTER,1);
	evdev_client_queue_locked(&client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_test_check(evdev_client_queue_locked(&client,&event),"publish an event allowed by the key mask");
	count=evdev_client_read_locked(&client,events,ARRAYLEN(events));
	evdev_test_check(
		count==2&&events[0].code==KEY_ENTER&&events[1].code==SYN_REPORT,
		"apply a per-code mask without filtering synchronization"
	);
	client.masks[EV_SYN]=typemask;
	typemask[EV_REL/64U]|=BIT(EV_REL%64U);
	event=evdev_test_event(EV_KEY,KEY_ENTER,0);
	evdev_test_check(!evdev_client_queue_locked(&client,&event),"filter an entire event type");
	client.masks[EV_SYN]=NULL;
	event=evdev_test_event(EV_KEY,KEY_MAX+1U,1);
	evdev_client_queue_locked(&client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(&client,&event);
	count=evdev_client_read_locked(&client,events,ARRAYLEN(events));
	evdev_test_check(
		count==2&&events[0].code==KEY_MAX+1U,
		"leave unknown event codes unfiltered for forward compatibility"
	);
	evdev_test_check(
		evdev_mask_count(EV_SYN)==EV_CNT&&evdev_mask_count(EV_KEY)==KEY_MAX+1U,
		"report Linux-compatible event mask geometry"
	);
}

static void evdev_test_clock_switch(void){
	evdev_device device={0};
	evdev_client client={0};
	evdev_event event,events[4],monotonic,realtime,boottime,selected;
	size_t count;
	spinlock_init(&device.lock);
	spinlock_init(&client.lock);
	client.device=&device;
	client.clock_id=CLOCK_MONOTONIC;
	client.clock_available=true;
	client.wait=wait_queue_initiator("evdev-clock-test");
	monotonic=evdev_test_event(EV_KEY,KEY_A,1);
	realtime=monotonic,boottime=monotonic;
	realtime.tv_sec=2,boottime.tv_sec=3;
	client.clock_id=CLOCK_BOOTTIME;
	selected=evdev_client_clock_event_locked(&client,&monotonic,&realtime,&boottime);
	evdev_test_check(selected.tv_sec==3,"select CLOCK_BOOTTIME timestamps for an evdev client");
	client.clock_available=false;
	selected=evdev_client_clock_event_locked(&client,&monotonic,&realtime,&boottime);
	evdev_test_check(selected.tv_sec==monotonic.tv_sec,"fall back to monotonic when a selected clock is unavailable");
	client.clock_id=CLOCK_MONOTONIC;
	client.clock_available=true;
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(&client,&event);
	evdev_test_check(
		evdev_client_set_clock(&client,CLOCK_BOOTTIME)==0&&
		client.clock_id==CLOCK_BOOTTIME&&client.count==1&&client.ready_count==0,
		"switch clocks and replace pending data with SYN_DROPPED"
	);
	event=evdev_test_event(EV_KEY,KEY_ENTER,1);
	evdev_client_queue_locked(&client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(&client,&event);
	count=evdev_client_read_locked(&client,events,ARRAYLEN(events));
	evdev_test_check(
		count==3&&events[0].type==EV_SYN&&events[0].code==SYN_DROPPED&&
		events[1].code==KEY_ENTER&&events[2].code==SYN_REPORT,
		"publish clock discontinuity before subsequent input"
	);
	evdev_test_check(
		evdev_client_set_clock(&client,(clockid_t)-1)==EINVAL&&
		client.clock_id==CLOCK_BOOTTIME,
		"reject an unsupported evdev timestamp clock"
	);
	event=evdev_test_event(EV_REL,REL_X,13);
	evdev_client_queue_locked(&client,&event);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_client_queue_locked(&client,&event);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(&client,&event);
	count=evdev_client_read_locked(&client,events,1);
	evdev_test_check(count==1&&client.frame_started,"clock test starts with a partially consumed frame");
	evdev_test_check(
		evdev_client_set_clock(&client,CLOCK_MONOTONIC)==0&&!client.frame_started&&client.count==1&&!client.ready_count&&
		client.events[client.tail].code==SYN_DROPPED,
		"changing timestamp clocks abandons the previous partial frame and retains only a discontinuity marker"
	);
	event=evdev_test_event(EV_SYN,SYN_REPORT,0);
	evdev_client_queue_locked(&client,&event);
	count=evdev_client_read_locked(&client,events,1);
	evdev_test_check(
		count==1&&events[0].code==SYN_DROPPED&&client.frame_started&&
		evdev_client_revoke(&client,0)==0&&client.revoked&&!client.frame_started&&client.count==1&&client.ready_count==1,
		"revoke abandons a consumed resync prefix without changing the retained event data"
	);
	event=evdev_test_event(EV_KEY,KEY_A,1);
	evdev_test_check(!evdev_client_queue_locked(&client,&event)&&client.count==1,"revoked clients cannot reopen a frame cursor");
}

static void evdev_test_irq_safe_locks(void){
	evdev_device device={.refs=1};
	evdev_client client={
		.device=&device,
		.clock_id=CLOCK_MONOTONIC,
		.clock_available=true,
	};
	evdev_device*reference;
	uintn_t outer_flags;
	bool preserved;
	int clock_result,revoke_result;
	spinlock_init(&device.lock);
	spinlock_init(&client.lock);
	client.wait=wait_queue_initiator("evdev-irq-test");
	client.count=1;
	client.frame_started=true;
	outer_flags=irq_save();
	preserved=!irq_enabled();
	reference=evdev_device_get(&device);
	preserved=preserved&&reference==&device&&!irq_enabled();
	if(reference)evdev_device_put(reference);
	preserved=preserved&&device.refs==1&&!irq_enabled();
	clock_result=evdev_client_set_clock(&client,CLOCK_BOOTTIME);
	preserved=preserved&&clock_result==0&&!irq_enabled();
	revoke_result=evdev_client_revoke(&client,0);
	preserved=preserved&&revoke_result==0&&!irq_enabled();
	irq_restore(outer_flags);
	evdev_test_check(
		preserved&&client.clock_id==CLOCK_BOOTTIME&&client.revoked&&
		client.count==1&&client.events[0].type==EV_SYN&&
		client.events[0].code==SYN_DROPPED&&!client.frame_started,
		"preserve masked IRQ state through evdev device and client locks"
	);
}

static void evdev_test_ioctl_capabilities(void){
	evdev_device*device=zalloc(sizeof(*device));
	evdev_client*client=zalloc(sizeof(*client));
	input_dev*input=zalloc(sizeof(*input));
	file*fo=zalloc(sizeof(*fo));
	if(unlikely(!device||!client||!input||!fo)){
		evdev_test_check(false,"allocate the evdev ioctl capability test device");
		goto out;
	}
	spinlock_init(&input->event_lock);
	spinlock_init(&device->lock);
	device->input=input;
	client->device=device;
	fo->private=client;
	evdev_test_check(
		evdev_ioctl(fo,EVIOCGBIT(EV_REP,0),0,NULL,NULL)==EINVAL,
		"reject EVIOCGBIT for the Linux-unsupported EV_REP code bitmap"
	);
	evdev_test_check(
		evdev_ioctl(fo,EVIOCGABS(ABS_X),0,NULL,NULL)==EINVAL,
		"reject absolute-axis ioctls on a device without EV_ABS"
	);
	input->evbit[EV_ABS/64U]|=BIT(EV_ABS%64U);
	evdev_test_check(
		evdev_ioctl(fo,EVIOCGABS(ABS_X),0,NULL,NULL)==EFAULT,
		"recognize absolute-axis ioctls once the device advertises EV_ABS"
	);
	out:
	free(input);
	free(fo);
	free(client);
	free(device);
}

static void evdev_test_real_device_is_readonly(void){
	input_dev*input=zalloc(sizeof(*input));
	evdev_device*device=zalloc(sizeof(*device));
	evdev_client*client=zalloc(sizeof(*client));
	file*fo=zalloc(sizeof(*fo));
	bool registered=false;
	int r;
	if(unlikely(!input||!device||!client||!fo)){
		evdev_test_check(false,"allocate a real evdev policy test device");
		free(fo);
		free(client);
		free(device);
		free(input);
		return;
	}
	spinlock_init(&device->lock);
	device->input=input;
	client->device=device;
	fo->private=client;
	input->name="evdev-real-readonly-test";
	input->phys="evdev-real-readonly-test/0";
	input->kind=INPUT_DEVICE_KEYBOARD;
	r=input_set_capability(input,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(input,EV_REP,REP_DELAY);
	if(!r)r=input_set_capability(input,EV_REP,REP_PERIOD);
	if(!r)r=input_register_device(input);
	registered=r==0;
	evdev_test_check(registered,"register a real keyboard for evdev mutation policy tests");
	if(registered){
		evdev_test_check(evdev_ioctl(fo,EVIOCGRAB,1,NULL,NULL)==EPERM&&!device->grab,
			"evdev cannot grab a real keyboard");
		evdev_test_check(evdev_ioctl(fo,EVIOCSREP,1,NULL,NULL)==EPERM,
			"evdev cannot change repeat timing on a real keyboard");
		evdev_test_check(evdev_ioctl(fo,EVIOCSKEYCODE,1,NULL,NULL)==EPERM,
			"evdev cannot change the keymap on a real keyboard");
		(void)input_unregister_device(input);
	}
	free(fo);
	free(client);
	free(device);
	free(input);
}

typedef struct evdev_inject_handler_state{
	unsigned events;
	unsigned last_type;
	unsigned last_code;
	int last_value;
	bool last_synthetic;
}evdev_inject_handler_state;

typedef struct evdev_inject_device_state{
	unsigned outputs[EV_CNT];
	unsigned playbacks;
	unsigned last_effect;
	int last_value;
}evdev_inject_device_state;

static void evdev_test_inject_event(
	input_dev*device,unsigned type,unsigned code,
	int value,void*data
){
	evdev_inject_handler_state*state=data;
	(void)device;
	state->events++;
	state->last_type=type;
	state->last_code=code;
	state->last_value=value;
}

static void evdev_test_repeat_event_data(
	input_dev*device,const input_event_data*event,void*data
){
	evdev_inject_handler_state*state=data;
	(void)device;
	if(event->type==EV_KEY&&event->value==2){
		state->events++;
		state->last_synthetic=event->synthetic;
	}
}

static int evdev_test_inject_output(input_dev*device,unsigned type,unsigned code,int value){
	evdev_inject_device_state*state=input_get_drvdata(device);
	(void)code;
	(void)value;
	if(type<=EV_MAX)state->outputs[type]++;
	return 0;
}

static int evdev_test_inject_ff_upload(
	input_dev*device,input_ff_effect*effect,const input_ff_effect*old
){
	(void)device;
	(void)effect;
	(void)old;
	return 0;
}

static int evdev_test_inject_ff_playback(input_dev*device,unsigned effect_id,int value){
	evdev_inject_device_state*state=input_get_drvdata(device);
	state->playbacks++;
	state->last_effect=effect_id;
	state->last_value=value;
	return 0;
}

static void evdev_test_event_injection(void){
	evdev_inject_handler_state source_state={0},owner_state={0};
	evdev_inject_device_state device_state={0};
	input_handler source={.event=evdev_test_inject_event,.data=&source_state};
	input_handler owner={.event=evdev_test_inject_event,.data=&owner_state};
	input_handler*grabber=NULL;
	input_event_data queued;
	input_ff_effect effect={
		.type=FF_RUMBLE,
		.id=-1,
		.u.rumble={
			.strong_magnitude=0x2000,
			.weak_magnitude=0x1000,
		},
	};
	input_dev*device;
	int effect_owner;
	bool device_registered=false,source_registered=false,owner_registered=false;
	int r;
	device=malloc(sizeof(*device));
	if(unlikely(!device)){
		evdev_test_check(false,"allocate the source-aware injection test device");
		return;
	}
	memzero(device,sizeof(*device));
	device->name="evdev-test-injection";
	device->driver_data=&device_state;
	device->output_event=evdev_test_inject_output;
	r=input_set_capability(device,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(device,EV_REL,REL_X);
	if(!r)r=input_set_abs_params(device,ABS_X,0,1024,0,0,1);
	if(!r)r=input_set_capability(device,EV_MSC,MSC_SCAN);
	if(!r)r=input_set_capability(device,EV_LED,LED_NUML);
	if(!r)r=input_set_capability(device,EV_SND,0);
	if(!r)r=input_set_capability(device,EV_REP,REP_DELAY);
	if(!r)r=input_set_capability(device,EV_FF,FF_RUMBLE);
	if(!r)r=input_set_capability(device,EV_PWR,0);
	if(!r)r=input_ff_create(device,2);
	evdev_test_check(r==0,"prepare all injected event classes");
	if(r)goto cleanup;
	device->ff->upload=evdev_test_inject_ff_upload;
	device->ff->playback=evdev_test_inject_ff_playback;
	if(!(r=input_register_device(device)))device_registered=true;
	evdev_test_check(device_registered,"register the source-aware injection test device");
	if(r)goto cleanup;
	r=input_ff_upload(device,&effect,&effect_owner);
	evdev_test_check(r==0&&effect.id==0,"upload an effect for effect-ID injection");
	if(r)goto cleanup;
	{
		file*first_file=NULL,*second_file=NULL;
		input_ff_effect evdev_effect=effect;
		evdev_event ff_event={.type=EV_FF,.code=1,.value=3};
		evdev_device*evdev=(evdev_device*)device->evdev_data;
		char path[FILE_PATH_MAX];
		size_t written=0;
		int first_write,second_write;
		if(evdev&&snprintf(path,sizeof(path),"/dev/%s",evdev->name)<(int)sizeof(path)&&
			!file_open(NULL,&first_file,path,FILE_RW)&&
			!file_open(NULL,&second_file,path,FILE_RW)){
			evdev_effect.id=-1;
			r=input_ff_upload(device,&evdev_effect,first_file->private);
			evdev_test_check(!r&&evdev_effect.id==1,
				"allocate an effect for each real evdev open");
			ff_event.code=(uint16_t)evdev_effect.id;
				second_write=file_write(second_file,&ff_event,sizeof(ff_event),&written);
				evdev_test_check(second_write==EPERM&&!written&&device_state.playbacks==0,
					"evdev write cannot play force feedback on a real device");
			written=0;
			first_write=file_write(first_file,&ff_event,sizeof(ff_event),&written);
				evdev_test_check(first_write==EPERM&&!written&&device_state.playbacks==0,
					"even an effect owner cannot play through a real evdev node");
			/* Real evdev nodes reject every write before input handlers run.  The
			 * in-flight revoke race belongs to virtual-device coverage; keeping it
			 * here would wait forever for a callback that policy intentionally
			 * suppresses. */
		}else{
			evdev_test_check(false,"open the registered evdev node for production-path checks");
		}
		if(second_file)file_close(second_file);
		if(first_file)file_close(first_file);
		input_flush_events(device);
		device_state.playbacks=0;
	}
	if(!(r=input_register_handler(&source)))source_registered=true;
	if(!r&&!(r=input_register_handler(&owner)))owner_registered=true;
	evdev_test_check(source_registered&&owner_registered,"register independent injecting and grabbing handlers");
	if(r)goto cleanup;
	if(!(r=input_grab_device(device,&owner)))grabber=&owner;
	evdev_test_check(grabber==&owner,"grab the injection test device from another handler");
	if(r)goto cleanup;
	{
		unsigned plays=device_state.playbacks;
		input_event(device,EV_FF,(unsigned)effect.id,3);
		evdev_test_check(device_state.playbacks==plays,
			"direct input events cannot drive an owned force-feedback slot");
		evdev_test_check(
			input_output_event(device,EV_FF,(unsigned)effect.id,3)==EACCES&&
			device_state.playbacks==plays,
			"the output path rejects a missing force-feedback owner");
		input_inject_event(device,&owner,EV_FF,(unsigned)effect.id,3);
		evdev_test_check(device_state.playbacks==plays,
			"injected force-feedback rejects a missing slot owner");
		input_flush_events(device);
		owner_state.events=0;
	}
	input_inject_event(device,&source,EV_KEY,KEY_A,1);
	evdev_test_check(
		source_state.events==0&&owner_state.events==0&&
		!(device->keystate[KEY_A/64U]&BIT(KEY_A%64U))&&
		input_fetch_events(device,&queued,1)==0,
		"reject injection while another handler owns the grab"
	);
	input_inject_event(device,&owner,EV_KEY,KEY_A,1);
	input_inject_event(device,&owner,EV_REL,REL_X,4);
	input_inject_event(device,&owner,EV_ABS,ABS_X,321);
	input_inject_event(device,&owner,EV_MSC,MSC_SCAN,0x55);
	input_inject_event(device,&owner,EV_LED,LED_NUML,1);
	input_inject_event(device,&owner,EV_SND,0,1);
	input_inject_event(device,&owner,EV_REP,REP_DELAY,450);
	input_inject_event(device,&owner,EV_FF,(unsigned)effect.id,3);
	input_inject_event(device,&owner,EV_PWR,0,1);
	evdev_test_check(
		owner_state.events==9&&source_state.events==0&&
		(device->keystate[KEY_A/64U]&BIT(KEY_A%64U))&&
		device->absinfo[ABS_X].value==321&&device->rep[REP_DELAY]==450,
		"inject key, relative, absolute, and state events through the grab owner"
	);
	evdev_test_check(
		device_state.outputs[EV_MSC]==1&&device_state.outputs[EV_LED]==1&&
		device_state.outputs[EV_SND]==1&&device_state.outputs[EV_REP]==1&&
		device_state.outputs[EV_PWR]==1,
		"forward injected output event classes to the input device"
	);
	evdev_test_check(
		!input_test_capability(device,EV_FF,(unsigned)effect.id)&&
		device_state.playbacks==0,
		"treat an unowned injected force-feedback code as denied"
	);
	input_inject_event_owned(device,&owner,&effect_owner,EV_FF,
		(unsigned)effect.id,3);
	evdev_test_check(device_state.playbacks==1&&
		device_state.last_effect==(unsigned)effect.id&&device_state.last_value==3,
		"an explicitly owned injection drives the force-feedback slot");
	(void)input_release_device(device,grabber);
	grabber=NULL;
	if(input_grab_device(device,&source)==0)grabber=&source;
	input_inject_event(device,&source,EV_KEY,KEY_A,0);
	evdev_test_check(
		grabber==&source&&source_state.events==1&&source_state.last_type==EV_KEY&&
			 source_state.last_code==KEY_A&&source_state.last_value==0&&owner_state.events==10,
		"accept injection from the handler that owns the grab"
	);
cleanup:
	if(grabber)(void)input_release_device(device,grabber);
	if(owner_registered)(void)input_unregister_handler(&owner);
	if(source_registered)(void)input_unregister_handler(&source);
	if(device_registered)(void)input_unregister_device(device);
	else input_ff_destroy(device);
	free(device);
}

typedef struct evdev_irq_state{
	unsigned events;
	bool callback_irq_disabled;
}evdev_irq_state;

static void evdev_test_irq_event(input_dev*device,unsigned type,unsigned code,int value,void*data){
	evdev_irq_state*state=data;
	(void)device;
	(void)type;
	(void)code;
	(void)value;
	state->events++;
	state->callback_irq_disabled=!irq_enabled();
}

static void evdev_test_input_irq_state(void){
	evdev_irq_state state={0};
	input_handler handler={.event=evdev_test_irq_event,.data=&state};
	input_event_data event;
	input_dev*device;
	uintn_t outer_flags;
	bool device_registered=false,handler_registered=false,reference=false,grabbed=false;
	bool preserved=true;
	int r;
	device=malloc(sizeof(*device));
	if(unlikely(!device)){
		evdev_test_check(false,"allocate the input IRQ-state test device");
		return;
	}
	memzero(device,sizeof(*device));
	device->name="evdev-test-irq-state";
	r=input_set_capability(device,EV_KEY,KEY_A);
	if(!r&&!(r=input_register_device(device)))device_registered=true;
	if(!r&&!(r=input_register_handler(&handler)))handler_registered=true;
	evdev_test_check(device_registered&&handler_registered,"register the input IRQ-state test fixtures");
	if(r)goto cleanup;
	outer_flags=irq_save();
	preserved=!irq_enabled();
	r=input_find_device(device->name)==device?0:ENOENT;
	preserved=preserved&&r==0&&!irq_enabled();
	if(input_device_get(device)==0)reference=true;
	preserved=preserved&&reference&&!irq_enabled();
	if(reference){
		input_device_put(device);
		reference=false;
	}
	preserved=preserved&&!irq_enabled();
	if(input_grab_device(device,&handler)==0)grabbed=true;
	preserved=preserved&&grabbed&&!irq_enabled();
	input_event(device,EV_KEY,KEY_A,1);
	preserved=preserved&&!irq_enabled();
	r=(int)input_fetch_events(device,&event,1);
	preserved=preserved&&r==1&&!irq_enabled();
	if(grabbed){
		r=input_release_device(device,&handler);
		preserved=preserved&&r==0&&!irq_enabled();
		if(!r)grabbed=false;
	}
	irq_restore(outer_flags);
	evdev_test_check(
		preserved&&state.events==1&&state.callback_irq_disabled&&
		event.type==EV_KEY&&event.code==KEY_A&&event.value==1,
		"preserve masked IRQ state through nested input core locks"
	);
cleanup:
	if(reference)input_device_put(device);
	if(grabbed)(void)input_release_device(device,&handler);
	if(handler_registered)(void)input_unregister_handler(&handler);
	if(device_registered)(void)input_unregister_device(device);
	free(device);
}

static int evdev_test_masked_get(input_dev*dev,input_keymap_entry*entry){
	(void)dev;(void)entry;
	return arch_irqs_disabled()?0:EDEADLK;
}

static int evdev_test_masked_set(input_dev*dev,const input_keymap_entry*entry,unsigned*old_keycode){
	(void)dev;(void)entry;(void)old_keycode;
	return arch_irqs_disabled()?0:EDEADLK;
}

static void evdev_test_repeat_keymap(void){
	input_dev*device;
	input_event_data repeat_events[12];
	input_keymap_entry entry={
		.len=sizeof(uint32_t),
	};
	uint32_t scancode=KEY_A;
	uint64_t generation,deadline;
	size_t repeat_count;
	bool registered=false,saw_repeat=false;
	evdev_inject_handler_state injected={0};
	input_handler injected_handler={.event_data=evdev_test_repeat_event_data,.data=&injected};
	bool handler_registered=false;
	int r;
	device=malloc(sizeof(*device));
	if(unlikely(!device)){
		evdev_test_check(false,"allocate the repeat and keymap test device");
		return;
	}
	memzero(device,sizeof(*device));
	device->name="evdev-test-keyboard";
	device->kind=INPUT_DEVICE_KEYBOARD;
	memcpy(entry.scancode,&scancode,sizeof(scancode));
	r=input_set_capability(device,EV_KEY,KEY_A);
	if(!r)r=input_register_device(device);
	registered=r==0;
	evdev_test_check(registered,"register a keyboard for repeat and keymap tests");
	if(!registered){
		free(device);
		return;
	}
	evdev_test_check(
		device->softrepeat&&device->rep[REP_DELAY]==250U&&device->rep[REP_PERIOD]==33U&&
		input_test_capability(device,EV_REP,REP_DELAY)&&
		input_test_capability(device,EV_REP,REP_PERIOD)&&
		(device->repbit[REP_DELAY/64U]&(UINT64_C(1)<<(REP_DELAY%64U)))!=0&&
		(device->repbit[REP_PERIOD/64U]&(UINT64_C(1)<<(REP_PERIOD%64U)))!=0,
		"install Linux software-repeat defaults and advertise EV_REP bits"
	);
	evdev_test_check(
		input_set_repeat(device,400U,40U)==0&&
		device->rep[REP_DELAY]==400U&&device->rep[REP_PERIOD]==40U,
		"update repeat delay and period"
	);
	(void)input_set_repeat(device,INT_MAX,40U);
	input_flush_events(device);
	uint64_t pressed=timer_read_milliseconds();
	input_event(device,EV_KEY,KEY_A,1);
	spinlock_lock(&device->event_lock);
	generation=device->repeat_generation;
	deadline=device->repeat_deadline_ms;
	r=device->repeat_active&&device->repeat_key==KEY_A&&
		deadline>=pressed+INT_MAX;
	spinlock_unlock(&device->event_lock);
	evdev_test_check(r,"arm software repeat after a key press");
	input_event(device,EV_KEY,KEY_A,2);
	spinlock_lock(&device->event_lock);
	r=device->repeat_active&&device->repeat_generation==generation&&
		device->repeat_deadline_ms==deadline;
	spinlock_unlock(&device->event_lock);
	evdev_test_check(r,"leave the repeat deadline unchanged for an autorepeat event");
	input_event(device,EV_KEY,KEY_A,0);
	(void)input_set_repeat(device,5U,1000U);
	input_flush_events(device);
	input_event(device,EV_KEY,KEY_A,1);
	input_sync(device);
	selftest_wait_while(!saw_repeat){
		repeat_count=input_fetch_events(device,repeat_events,ARRAYLEN(repeat_events));
		for(size_t i=0;i<repeat_count;i++)if(
			repeat_events[i].type==EV_KEY&&repeat_events[i].code==KEY_A&&
			repeat_events[i].value==2
		)saw_repeat=true;
		if(!saw_repeat)task_msleep(1);
	}
	input_event(device,EV_KEY,KEY_A,0);
	input_sync(device);
	spinlock_lock(&device->event_lock);
	r=saw_repeat&&!device->repeat_active&&
		!(device->keystate[KEY_A/64U]&BIT(KEY_A%64U));
	spinlock_unlock(&device->event_lock);
	evdev_test_check(r,"generate software autorepeat events and cancel them on key release");
	(void)input_set_repeat(device,5U,10U);
	if(!input_register_handler(&injected_handler))handler_registered=true;
	injected.events=0;
	if(handler_registered){
		input_flush_events(device);
		input_inject_event(device,&injected_handler,EV_KEY,KEY_A,1);
		selftest_wait_while(!injected.events)task_msleep(1);
		input_inject_event(device,&injected_handler,EV_KEY,KEY_A,0);
	}
	evdev_test_check(handler_registered&&injected.last_synthetic,
		"synthetic key autorepeat remains tagged as injected");
	if(handler_registered)(void)input_unregister_handler(&injected_handler);
	evdev_test_check(
		input_get_keycode(device,&entry)==0&&entry.keycode==KEY_A&&entry.index==KEY_A,
		"translate a scalar scancode through the generic keymap"
	);
	entry.keycode=KEY_ENTER;
	evdev_test_check(
		input_set_keycode(device,&entry)==0&&
		input_test_capability(device,EV_KEY,KEY_ENTER)&&
		!input_test_capability(device,EV_KEY,KEY_A),
		"remap a key and update the advertised key bitmap"
	);
	entry.len=3;
	evdev_test_check(input_get_keycode(device,&entry)==EINVAL,"reject a non-scalar legacy scancode");
	entry.len=sizeof(unsigned);
	device->getkeycode=evdev_test_masked_get;
	device->setkeycode=evdev_test_masked_set;
	evdev_test_check(!input_get_keycode(device,&entry)&&!input_set_keycode(device,&entry),
		"keep out the interrupt that reports events while the keymap is used");
	device->getkeycode=NULL,device->setkeycode=NULL;
	evdev_test_check(input_unregister_device(device)==0,"unregister the repeat and keymap test device");
	free(device);
}

static void evdev_test_mt_slots(void){
	input_dev*device;
	int values[3]={0};
	unsigned copied=0;
	bool registered=false;
	int r;
	device=malloc(sizeof(*device));
	if(unlikely(!device)){
		evdev_test_check(false,"allocate the multitouch slot test device");
		return;
	}
	memzero(device,sizeof(*device));
	device->name="evdev-test-multitouch";
	device->kind=INPUT_DEVICE_TOUCHSCREEN;
	r=input_mt_init_slots(device,3,INPUT_MT_DIRECT);
	if(!r)r=input_set_abs_params(device,ABS_MT_POSITION_X,0,1024,0,0,1);
	if(!r)r=input_register_device(device);
	registered=r==0;
	evdev_test_check(registered,"register a multitouch slot device");
	if(!registered){
		free(device);
		return;
	}
	input_mt_slot(device,0);
	input_report_abs(device,ABS_MT_POSITION_X,120);
	input_mt_report_slot_state(device,MT_TOOL_FINGER,true);
	input_mt_slot(device,1);
	input_report_abs(device,ABS_MT_POSITION_X,640);
	input_mt_report_slot_state(device,MT_TOOL_PEN,true);
	evdev_test_check(
		input_mt_get_slots(device,ABS_MT_POSITION_X,values,ARRAYLEN(values),&copied)==0&&
		copied==3&&values[0]==120&&values[1]==640&&values[2]==0,
		"snapshot all requested multitouch slot values"
	);
	evdev_test_check(
		input_mt_get_slots(device,ABS_X,values,ARRAYLEN(values),&copied)==EINVAL,
		"reject a non-multitouch slot request"
	);
	evdev_test_check(input_unregister_device(device)==0,"unregister the multitouch test device");
	free(device);
}

typedef struct evdev_ff_test_state{
	unsigned uploads;
	unsigned updates;
	unsigned erases;
	unsigned playbacks;
	int last_value;
	uint16_t gain;
}evdev_ff_test_state;

static int evdev_test_ff_upload(
	input_dev*device,input_ff_effect*effect,const input_ff_effect*old
){
	evdev_ff_test_state*state=input_get_drvdata(device);
	(void)effect;
	state->uploads++;
	if(old)state->updates++;
	return 0;
}

static int evdev_test_ff_erase(input_dev*device,unsigned effect_id){
	evdev_ff_test_state*state=input_get_drvdata(device);
	(void)effect_id;
	state->erases++;
	return 0;
}

static int evdev_test_ff_playback(input_dev*device,unsigned effect_id,int value){
	evdev_ff_test_state*state=input_get_drvdata(device);
	(void)effect_id;
	state->playbacks++;
	state->last_value=value;
	return 0;
}

static void evdev_test_ff_gain(input_dev*device,uint16_t value){
	evdev_ff_test_state*state=input_get_drvdata(device);
	state->gain=value;
}

static void evdev_test_force_feedback(void){
	evdev_ff_test_state state={0};
	input_dev*device;
	input_ff_effect effect={
		.type=FF_RUMBLE,
		.id=-1,
		.u.rumble={
			.strong_magnitude=0x4000,
			.weak_magnitude=0x2000,
		},
	};
	int first_owner,second_owner;
	device=malloc(sizeof(*device));
	if(unlikely(!device)){
		evdev_test_check(false,"allocate the force-feedback test device");
		return;
	}
	memzero(device,sizeof(*device));
	device->name="evdev-test-force-feedback";
	device->driver_data=&state;
	spinlock_init(&device->event_lock);
	completion_init(&device->users_idle,"evdev-ff-test");
	device->registered=true;
	input_set_capability(device,EV_FF,FF_RUMBLE);
	input_set_capability(device,EV_FF,FF_CONSTANT);
	input_set_capability(device,EV_FF,FF_GAIN);
	evdev_test_check(input_ff_create(device,2)==0,"create a force-feedback effect table");
	if(!device->ff){
		free(device);
		return;
	}
	device->ff->upload=evdev_test_ff_upload;
	device->ff->erase=evdev_test_ff_erase;
	device->ff->playback=evdev_test_ff_playback;
	device->ff->set_gain=evdev_test_ff_gain;
	evdev_test_check(
		input_ff_upload(device,&effect,&first_owner)==0&&effect.id==0&&state.uploads==1,
		"upload and allocate a force-feedback effect"
	);
	evdev_test_check(
		input_ff_upload(device,&effect,&second_owner)==EACCES,
		"enforce per-client force-feedback ownership"
	);
	effect.u.rumble.strong_magnitude=0x6000;
	evdev_test_check(
		input_ff_upload(device,&effect,&first_owner)==0&&state.updates==1,
		"update a compatible owned force-feedback effect"
	);
	effect.type=FF_CONSTANT;
	evdev_test_check(
		input_ff_upload(device,&effect,&first_owner)==EINVAL&&state.uploads==2,
		"reject an incompatible force-feedback update"
	);
	effect.type=FF_RUMBLE;
	evdev_test_check(
		input_ff_event(device,EV_FF,0,3)==EACCES&&state.playbacks==0,
		"reject a missing owner through the force-feedback event hook"
	);
	evdev_test_check(
		input_output_event(device,EV_FF,0,3)==EACCES&&state.playbacks==0,
		"reject a missing owner through the input output path"
	);
	evdev_test_check(
		input_ff_event_owned(device,EV_FF,0,3,&first_owner)==0&&
		state.playbacks==1&&state.last_value==3,
		"play an uploaded effect through the owned force-feedback hook"
	);
	evdev_test_check(
		input_output_event(device,EV_FF,FF_GAIN,0x3456)==0&&state.gain==0x3456,
		"apply force-feedback gain through its device hook"
	);
	evdev_test_check(
		input_ff_erase(device,0,&second_owner)==EACCES&&
		input_ff_erase(device,0,&first_owner)==0&&state.erases==1,
		"erase only an effect owned by the requesting client"
	);
	effect.id=-1;
	input_ff_upload(device,&effect,&first_owner);
	effect.id=-1;
	input_ff_upload(device,&effect,&second_owner);
	input_ff_flush(device,&first_owner);
	evdev_test_check(
		device->ff->owners[0]==NULL&&device->ff->owners[1]==&second_owner,
		"flush only effects belonging to one evdev client"
	);
	device->registered=false;
	input_ff_destroy(device);
	evdev_test_check(
		device->ff==NULL&&!(device->evbit[EV_FF/64U]&BIT(EV_FF%64U))&&state.erases==3,
		"destroy the force-feedback table and its remaining effects"
	);
	free(device);
}

static int evdev_selftest(void){
	evdev_test_passed=evdev_test_failed=0;
	log_debug("=== evdev self test start ===");
	evdev_test_packet_queues();
	evdev_test_overflow();
	evdev_test_state_flush();
	evdev_test_masks();
	evdev_test_clock_switch();
	evdev_test_irq_safe_locks();
	evdev_test_ioctl_capabilities();
	evdev_test_real_device_is_readonly();
	evdev_test_event_injection();
	evdev_test_input_irq_state();
	evdev_test_repeat_keymap();
	evdev_test_mt_slots();
	evdev_test_force_feedback();
	log_info(
		"=== evdev self test done: %zu passed, %zu failed ===",
		evdev_test_passed,evdev_test_failed
	);
	return evdev_test_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(evdev,"evdev","evdev client queue self test",evdev_selftest,SELFTEST_DEFAULT);
