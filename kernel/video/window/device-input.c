/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Translate compositor-seat input into per-window userspace events.
 */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<sys/window.h>
#include<kernel/core/spinlock.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/seat.h>
#include"device-private.h"
#include"seat-private.h"

int window_device_input_modes_write(ipcbus_writer*w,window_device*windowdev){
	window_seat_input_modes modes;
	bool role_seen[INPUT_IME_ROLE_COUNT]={0};
	if(!windowdev||!windowdev->seat)return ENODEV;
	if(window_seat_get_input_modes(windowdev->seat,&modes))return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"attachGeneration");ipcbus_write_int(w,modes.attach_generation);
	ipcbus_write_key(w,"inputRevision");ipcbus_write_int(w,modes.input_revision);
	ipcbus_write_key(w,"seat");ipcbus_write_int(w,modes.seat);
	ipcbus_write_key(w,"modes");ipcbus_write_array_begin(w);
	for(unsigned index=0;index<modes.count;index++){
		input_ime_role role=modes.sources[index].role;
		if(role>=INPUT_IME_ROLE_COUNT||role_seen[role])continue;
		role_seen[role]=true;
		ipcbus_write_string(w,input_ime_role_name(role));
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"sources");ipcbus_write_array_begin(w);
	for(unsigned index=0;index<modes.count;index++){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");ipcbus_write_int(w,modes.sources[index].id);
		ipcbus_write_key(w,"kind");
		ipcbus_write_string(w,input_ime_role_name(modes.sources[index].role));
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

int window_device_input_modes_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*priv
){
	(void)read;
	return window_device_input_modes_write(w,priv);
}

/* The public source kinds are the input core's kinds. */
_Static_assert(WINDOW_INPUT_SOURCE_REMOTE_CONTROL==INPUT_DEVICE_REMOTE_CONTROL,"window input source kinds");
_Static_assert(WINDOW_INPUT_SOURCE_GAMEPAD==INPUT_DEVICE_GAMEPAD,"window input source kinds");

static uint32_t window_device_input_type(window_seat_event_type type){
	switch(type){
		case WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN:return WINDOW_EVENT_KEYBOARD_FOCUS_IN;
		case WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT:return WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
		case WINDOW_SEAT_EVENT_KEYBOARD_KEY:return WINDOW_EVENT_KEYBOARD_KEY;
		case WINDOW_SEAT_EVENT_KEYBOARD_RESET:return WINDOW_EVENT_KEYBOARD_RESET;
		case WINDOW_SEAT_EVENT_GAMEPAD:return WINDOW_EVENT_GAMEPAD;
		case WINDOW_SEAT_EVENT_ROTARY:return WINDOW_EVENT_ROTARY;
		case WINDOW_SEAT_EVENT_POINTER_ENTER:return WINDOW_EVENT_POINTER_ENTER;
		case WINDOW_SEAT_EVENT_POINTER_LEAVE:return WINDOW_EVENT_POINTER_LEAVE;
		case WINDOW_SEAT_EVENT_POINTER_MOTION:return WINDOW_EVENT_POINTER_MOTION;
		case WINDOW_SEAT_EVENT_POINTER_BUTTON:return WINDOW_EVENT_POINTER_BUTTON;
		case WINDOW_SEAT_EVENT_POINTER_AXIS:return WINDOW_EVENT_POINTER_AXIS;
		case WINDOW_SEAT_EVENT_POINTER_CANCEL:return WINDOW_EVENT_POINTER_CANCEL;
		case WINDOW_SEAT_EVENT_TOUCH_DOWN:return WINDOW_EVENT_TOUCH_DOWN;
		case WINDOW_SEAT_EVENT_TOUCH_MOTION:return WINDOW_EVENT_TOUCH_MOTION;
		case WINDOW_SEAT_EVENT_TOUCH_UP:return WINDOW_EVENT_TOUCH_UP;
		case WINDOW_SEAT_EVENT_TOUCH_CANCEL:return WINDOW_EVENT_TOUCH_CANCEL;
		case WINDOW_SEAT_EVENT_STYLUS_DOWN:return WINDOW_EVENT_STYLUS_DOWN;
		case WINDOW_SEAT_EVENT_STYLUS_MOTION:return WINDOW_EVENT_STYLUS_MOTION;
		case WINDOW_SEAT_EVENT_STYLUS_UP:return WINDOW_EVENT_STYLUS_UP;
		case WINDOW_SEAT_EVENT_STYLUS_CANCEL:return WINDOW_EVENT_STYLUS_CANCEL;
		case WINDOW_SEAT_EVENT_GESTURE:return WINDOW_EVENT_GESTURE;
		case WINDOW_SEAT_EVENT_DEVICE_INPUT:return WINDOW_EVENT_DEVICE_INPUT;
	}
	return 0;
}

static bool window_device_stylus_type(uint32_t type){
	return type==WINDOW_EVENT_STYLUS_DOWN||
		type==WINDOW_EVENT_STYLUS_MOTION||
		type==WINDOW_EVENT_STYLUS_UP||
		type==WINDOW_EVENT_STYLUS_CANCEL;
}

struct window_event window_device_translate_input(const window_seat_event*source){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=window_device_input_type(source->type),
		.window_id=WINDOW_UAPI_ID_AUTO,
	};
	if(window_device_stylus_type(event.type))event.stylus=(struct window_event_stylus){
			.timestamp_ms=source->input.timestamp_ms,
			.sequence=source->input.sequence,
			.local_x=source->local_x,
			.local_y=source->local_y,
			.global_x=source->global_x,
			.global_y=source->global_y,
			.region=source->region,
			.slot=source->slot,
			.source_kind=source->source_kind,
			.target_frame=source->target.frame,
			.seat_serial=source->serial,
			.flags=source->stylus_flags,
			.pressure=source->stylus_pressure,
			.tilt_x=source->stylus_tilt_x,
			.tilt_y=source->stylus_tilt_y,
	};
	else event.input=(struct window_event_input){
			.timestamp_ms=source->input.timestamp_ms,
			.sequence=source->input.sequence,
			.local_x=source->local_x,
			.local_y=source->local_y,
			.global_x=source->global_x,
			.global_y=source->global_y,
			.region=source->region,
			.slot=source->slot,
			.source_kind=source->source_kind,
			.input_type=source->input.type,
			.input_code=source->input.code,
			.input_value=source->input.value,
			.locks=source->locks,
			.target_frame=source->target.frame,
			.seat_serial=source->type==WINDOW_SEAT_EVENT_GAMEPAD&&source->source_instance?
				source->source_instance:source->serial,
			.ui_expires_ns=0,
	};
	if(source->input.synthetic)event.flags|=WINDOW_EVENT_SYNTHETIC;
	if(source->type==WINDOW_SEAT_EVENT_GAMEPAD&&source->input.type==EV_SYN&&
		source->input.code==SYN_DROPPED)event.type=WINDOW_EVENT_GAMEPAD_RESET;
	if(source->type==WINDOW_SEAT_EVENT_GAMEPAD&&source->input.type==EV_ABS){
		event.input.input_minimum=source->input.minimum;
		event.input.input_maximum=source->input.maximum;
	}
	if(source->has_source){
		event.flags|=WINDOW_EVENT_HAS_SOURCE;
		if(!window_device_stylus_type(event.type)){
			event.input.source_bustype=source->source_id.bustype;
			event.input.source_vendor=source->source_id.vendor;
			event.input.source_product=source->source_id.product;
			event.input.source_version=source->source_id.version;
			event.input.source_instance=source->source_instance;
			event.input.source_generation=source->source_generation;
		}
	}
	if(source->has_target){
		event.flags|=WINDOW_EVENT_HAS_TARGET;
		event.window_id=source->target.config.id;
	}
	if(source->gesture_replay)event.flags|=WINDOW_EVENT_GESTURE_REPLAY;
	return event;
}

static bool window_device_input_reset(uint32_t type){
	return type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		type==WINDOW_EVENT_KEYBOARD_RESET||
		type==WINDOW_EVENT_POINTER_CANCEL||
		type==WINDOW_EVENT_TOUCH_CANCEL||type==WINDOW_EVENT_STYLUS_CANCEL||
		type==WINDOW_EVENT_GAMEPAD_RESET;
}

/* Focus moves and resets ask for nothing: a secure window hears them whoever caused them. */
static bool window_device_secure_refuses(const struct window_event*event){
	return (event->flags&WINDOW_EVENT_SYNTHETIC)&&event->type!=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&
		!window_device_input_reset(event->type);
}

/* What a window behind the lock still hears: where the focus is, and that what it held is gone. */
static bool window_device_crosses_lock(const struct window_event*event){
	return event->type==WINDOW_EVENT_KEYBOARD_FOCUS_IN||event->type==WINDOW_EVENT_POINTER_LEAVE||
		window_event_back_cancel(event)||window_device_input_reset(event->type);
}

#ifdef CONFIG_FULL_SELFTEST
static window_client_test_hook window_input_test_hook;

void window_client_set_input_test_hook(window_client_test_hook hook){
	window_input_test_hook=hook;
}
#endif

/*
 * Queues input for a window, whoever sends it; EBUSY if that is behind the
 * lock. The lock is set under clients_lock before it takes back what is held,
 * so whatever got in here is ahead of its cancel, in the queue or already on
 * its way to the client. An input method's keys are looked at under it too.
 * A back gesture or an action that cost the client an older event is there all
 * the same, and not to be sent again: only one that is not is EOVERFLOW.
 */
int window_client_queue_input_event(window_client*client,const struct window_event*event){
	uintn_t flags;
	bool queued=true,armed=false,overflowed;
	int r=0;
#ifdef CONFIG_FULL_SELFTEST
	if(window_input_test_hook)window_input_test_hook(client);
#endif
	flags=spinlock_lock_irqsave(&client->device->clients_lock);
	if(window_client_behind_lock_locked(client)&&!window_device_crosses_lock(event))r=EBUSY;
	else if(event->type==WINDOW_EVENT_GESTURE||event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		queued=window_client_queue_event_data_taken(client,event,&overflowed);
	else queued=window_client_queue_input_event_armed(client,event,window_device_input_reset(event->type),&armed);
	spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
	if(armed)window_client_ui_notify(client);
	return queued?r:EOVERFLOW;
}

static struct window_event window_device_translate_gesture(
	const window_seat_event*source
){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL,
		.window_id=WINDOW_UAPI_ID_AUTO,
		.serial=source->serial,
		.gesture={
			.gesture=source->gesture,
			.schema=1,
			.edge=0,
			.revision=source->gesture_revision,
			.timestamp_ms=source->input.timestamp_ms,
			.global_x=source->global_x,
			.global_y=source->global_y,
			.kind=source->gesture_kind,
			.slot=source->slot,
			.source_kind=source->source_kind,
			.source_bustype=source->gesture_source?source->gesture_source->id.bustype:0,
			.source_vendor=source->gesture_source?source->gesture_source->id.vendor:0,
			.source_product=source->gesture_source?source->gesture_source->id.product:0,
			.source_version=source->gesture_source?source->gesture_source->id.version:0,
			.source_instance=source->source_instance,
			.source_generation=source->source_generation,
			.contact_type=source->gesture_contact_type,
			.target_frame=source->has_target?source->target.frame:0,
		},
	};
	if(source->has_target){
		event.flags|=WINDOW_EVENT_HAS_TARGET;
		event.window_id=source->target.config.id;
	}
	return event;
}

void window_device_seat_event(
	window_seat*seat,const window_seat_event*source,void*data
){
	window_device*windowdev=data;
	window_client*target=NULL,*manager=NULL;
	struct window_event event;
	bool queued=true;
	uintn_t flags;
	(void)seat;
	if(unlikely(!windowdev||!source))return;
	if(source->type==WINDOW_SEAT_EVENT_GESTURE){
		flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		if(windowdev->manager&&windowdev->manager==(window_client*)source->gesture_owner&&
			windowdev->gesture_generation==source->gesture_generation&&
			windowdev->manager->manager&&
			windowdev->manager->listed&&window_client_get_locked(windowdev->manager))
			manager=windowdev->manager;
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		if(manager){
			event=window_device_translate_gesture(source);
			queued=window_client_queue_event_data_checked(manager,&event);
			window_client_put(manager);
		}
		if(!queued)window_seat_gesture_manager_overflow(seat,&(window_seat_gesture_owner){
			.identity=source->gesture_owner,.generation=source->gesture_generation,
		});
		return;
	}
	if(source->type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN||
		source->type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT)
		window_input_focus_changed(
			windowdev,source->type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN
		);
	event=window_device_translate_input(source);
	if(unlikely(!event.type))return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	for(window_client*client=windowdev->clients;client;client=client->next)
		if(client->has_window&&client->window_id==event.window_id&&
			window_client_get_locked(client)){target=client;break;}
	if(!source->target_only&&windowdev->manager&&windowdev->manager!=target&&windowdev->manager->manager&&
		windowdev->manager->listed&&window_client_get_locked(windowdev->manager))
		manager=windowdev->manager;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(target&&target->secure_input&&window_device_secure_refuses(&event)){
		window_client_put(target);
		target=NULL;
		if(manager){
			window_client_put(manager);
			manager=NULL;
		}
	}
	if(target){
		if(source->type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT||
			source->type==WINDOW_SEAT_EVENT_POINTER_LEAVE||
			source->type==WINDOW_SEAT_EVENT_POINTER_CANCEL||
				source->type==WINDOW_SEAT_EVENT_TOUCH_CANCEL||
				source->type==WINDOW_SEAT_EVENT_STYLUS_CANCEL)
			window_client_ui_cancel(target);
		queued=window_client_queue_input_event(target,&event)!=EOVERFLOW;
		window_client_put(target);
	}
	if(!queued&&source->gesture_target)
		(void)window_seat_gesture_target_overflow(seat,source);
	if(manager){
		event.flags|=WINDOW_EVENT_GLOBAL;
		/* Expiry belongs only to the targeted attachment, never the mirror. */
		event.input.ui_expires_ns=0;
		/* The manager observes the seat globally; target activity epochs do not
		 * gate its copy of the input stream. */
		event.cookie=0;
		(void)window_client_queue_event_data_checked(manager,&event);
		window_client_put(manager);
	}
}
