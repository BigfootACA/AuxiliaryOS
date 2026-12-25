/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"device-private.h"

static void window_client_frame_notify(display_frame_listener*listener,
	display_frame_event event,const display_frame_state*state,uint64_t cookie);

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
static void(*window_frame_request_test_hook)(window_client*client);
static int window_activity_finish_test_error;
void window_client_set_frame_request_test_hook(void(*hook)(window_client*client)){
	window_frame_request_test_hook=hook;
}
void window_client_set_activity_finish_test_error(int error){
	window_activity_finish_test_error=error;
}
void window_client_frame_test_init(window_client*client){
	client->frame_listener.notify=window_client_frame_notify;
	client->frame_listener.private=client;
	client->frame_generation=1;
	client->frame_listening=display_frame_listen(client->device->display,
		&client->frame_listener)==0;
}
#endif


static const char*window_frame_source_name(display_frame_source source){
	switch(source){
	case DISPLAY_FRAME_VBLANK:return "vblank";
	case DISPLAY_FRAME_TE:return "te";
	case DISPLAY_FRAME_SOFTWARE:return "software";
	default:return "none";
	}
}

static int window_client_frame_clock_publish_locked(window_client*client,
	const display_frame_state*given){
	display_frame_state state;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	char path[sizeof(client->device->path)+24U];
	int r;
	if(!client->bus)return 0;
	if(!given){
		r=display_frame_get(client->device->display,&state);
		if(r)return r;
		given=&state;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");
	ipcbus_write_bool(&writer,client->activity&&
		window_activity_draws(client->activity)&&given->connected&&!given->error);
	ipcbus_write_key(&writer,"pending");
	ipcbus_write_bool(&writer,client->frame_pending);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,(int64_t)client->frame_generation);
	ipcbus_write_key(&writer,"displayGeneration");
	ipcbus_write_int(&writer,(int64_t)given->generation);
	ipcbus_write_key(&writer,"intervalNs");
	ipcbus_write_int(&writer,(int64_t)(given->rate_millihz?
		1000000000000ULL/given->rate_millihz:0));
	ipcbus_write_key(&writer,"source");
	ipcbus_write_string(&writer,window_frame_source_name(given->source));
	ipcbus_write_key(&writer,"error");
	ipcbus_write_int(&writer,given->error);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r&&client->frame_clock_property)
		r=ipcbus_kproperty_set(client->frame_clock_property,data,length);
	else if(!r){
		snprintf(path,sizeof(path),WINDOW_ACTIVITY_PATH,client->device->path,client->id);
		r=ipcbus_kproperty_create_bus(path,"FrameClock",client->bus,data,length,
			&client->frame_clock_property);
	}
	ipcbus_writer_fini(&writer);
	if(!r)client->frame_display_generation=given->generation;
	return r;
}

static int window_client_frame_clock_publish(window_client*client,
	const display_frame_state*given){
	int r;
	mutex_lock_uninterruptible(&client->frame_lock);
	r=window_client_frame_clock_publish_locked(client,given);
	mutex_unlock(&client->frame_lock);
	return r;
}

static void window_client_frame_notify(display_frame_listener*listener,
	display_frame_event event,const display_frame_state*state,uint64_t cookie){
	window_client*client=container_of(listener,window_client,frame_listener);
	uint64_t requested_display_generation;
	struct window_event frame={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=client->window_id,
		.cookie=cookie,
	};
	if(!state||client->closing||client->closed)return;
	mutex_lock_uninterruptible(&client->frame_lock);
	requested_display_generation=client->frame_display_generation;
	if(event==DISPLAY_FRAME_GRANT&&client->frame_pending&&
		requested_display_generation==state->generation&&
		cookie==client->frame_cookie){
		client->frame_pending=false;
		client->frame_display_generation=state->generation;
		/* The generation is the only clock identity an app may retain. */
		frame.frame=client->frame_generation;
		window_client_queue_event_data(client,&frame);
		if(client->activity)
			(void)window_client_frame_clock_publish_locked(client,state);
	}else if(event==DISPLAY_FRAME_GRANT){
		/* A delayed grant belongs to the request which supplied its cookie. */
		if(client->frame_pending&&cookie==client->frame_cookie){
			/* The display consumed this request, but its generation is no
			 * longer usable.  Do not strand the client's pending bit. */
			client->frame_pending=false,client->frame_cookie=0;
			if(++client->frame_request_serial==0)client->frame_request_serial++;
			if(state->generation>client->frame_display_generation)
				client->frame_display_generation=state->generation;
			if(++client->frame_generation==0)client->frame_generation++;
			frame.flags|=WINDOW_EVENT_FRAME_CLOCK_CHANGED;
			frame.frame=client->frame_generation;
			window_client_queue_event_data(client,&frame);
			/* This callback may carry an older snapshot; publish the current
			 * clock rather than regressing the property generation. */
			if(client->activity)
				(void)window_client_frame_clock_publish_locked(client,NULL);
		}
		mutex_unlock(&client->frame_lock);
		return;
	}else if(event==DISPLAY_FRAME_CHANGED||event==DISPLAY_FRAME_DISCONNECTED||
		event==DISPLAY_FRAME_TIMING_LOST){
		uint64_t old_cookie=client->frame_pending?client->frame_cookie:0;
		client->frame_display_generation=state->generation;
		client->frame_pending=false,client->frame_cookie=0;
		if(++client->frame_request_serial==0)client->frame_request_serial++;
		if(++client->frame_generation==0)client->frame_generation++;
		frame.flags|=WINDOW_EVENT_FRAME_CLOCK_CHANGED;
		frame.frame=client->frame_generation;
		frame.cookie=old_cookie;
		window_client_queue_event_data(client,&frame);
		if(client->activity)
			(void)window_client_frame_clock_publish_locked(client,state);
	}else if(event!=DISPLAY_FRAME_DONE){
		client->frame_pending=false;
		if(client->activity)
			(void)window_client_frame_clock_publish_locked(client,state);
	}
	mutex_unlock(&client->frame_lock);
}

static void window_client_frame_cancel_locked(window_client*client){
	if(!client->frame_pending)return;
	display_frame_cancel(&client->frame_listener,client->frame_cookie);
	client->frame_pending=false,client->frame_cookie=0;
	if(++client->frame_request_serial==0)client->frame_request_serial++;
}

/* Only the manager changes visibility policy; calls here hold control_lock. */
static int window_client_activity_set(window_client*client,enum window_activity_state state){
	ipcbus_writer writer;
	const void*data;
	uint64_t revision=client->activity_revision+1;
	uint8_t history[WINDOW_ACTIVITY_HISTORY];
	size_t length,count=MIN(revision,WINDOW_ACTIVITY_HISTORY);
	int r;
	if(client->activity==state)return 0;
	if(!window_activity_can_transition(client->activity,state))return ESTALE;
	if(revision>INT64_MAX)return EOVERFLOW;
	for(size_t i=0;i+1<count;i++)
		history[i]=client->activity_history[(revision-count+i)%WINDOW_ACTIVITY_HISTORY];
	history[count-1]=state;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"state");
	ipcbus_write_int(&writer,state);
	ipcbus_write_key(&writer,"revision");
	ipcbus_write_int(&writer,(int64_t)revision);
	ipcbus_write_key(&writer,"history");
	ipcbus_write_blob(&writer,history,count);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r&&client->activity_property)
		r=ipcbus_kproperty_set(client->activity_property,data,length);
	else if(!r){
		char path[sizeof(client->device->path)+24U];
		snprintf(path,sizeof(path),WINDOW_ACTIVITY_PATH,client->device->path,client->id);
		r=ipcbus_kproperty_create_bus(path,WINDOW_ACTIVITY_PROPERTY,client->bus,data,length,&client->activity_property);
	}
	ipcbus_writer_fini(&writer);
	if(r)return r;
	/* Seat callbacks can run inside a window method holding control_lock. */
	spinlock_lock(&client->event_lock);
	client->activity=state;
	client->activity_revision=revision;
	spinlock_unlock(&client->event_lock);
	client->activity_history[(revision-1)%WINDOW_ACTIVITY_HISTORY]=state;
	mutex_lock_uninterruptible(&client->frame_lock);
	if(++client->frame_generation==0)client->frame_generation++;
	window_client_frame_cancel_locked(client);
	if(client->frame_clock_property)
		(void)window_client_frame_clock_publish_locked(client,NULL);
	mutex_unlock(&client->frame_lock);
	if(state==WINDOW_ACTIVITY_PAUSED){
		window_client_ui_cancel(client);
		window_client_drop_input_events(client);
		window_client_queue_event(client,WINDOW_EVENT_POINTER_CANCEL,
			WINDOW_EVENT_HAS_TARGET,client->activity_revision,0);
		window_client_queue_event(client,WINDOW_EVENT_TOUCH_CANCEL,
			WINDOW_EVENT_HAS_TARGET,client->activity_revision,0);
		window_client_queue_event(client,WINDOW_EVENT_STYLUS_CANCEL,
			WINDOW_EVENT_HAS_TARGET,client->activity_revision,0);
		window_client_queue_event(client,WINDOW_EVENT_KEYBOARD_RESET,
			WINDOW_EVENT_HAS_TARGET,client->activity_revision,0);
	}
	window_client_settle_focus(client);
	if(state==WINDOW_ACTIVITY_STOPPED||state==WINDOW_ACTIVITY_DESTROYED){
		window_staging_free(&client->staging);
		window_client_staging_settled(client);
	}
	/* The next buffer starts unpainted: keep the window out of compose until it presents. */
	if((state==WINDOW_ACTIVITY_CREATED||state==WINDOW_ACTIVITY_STOPPED)&&client->win&&
		(r=window_set_content_pending(client->win,true))!=0)return r;
	return 0;
}

int window_client_activity_create(window_client*client){
	int r;
	bool newly_listened=false;
	if(client->activity_property)return ESTALE;
	if(!(client->activity_history=malloc(WINDOW_ACTIVITY_HISTORY)))return ENOMEM;
	client->frame_listener.notify=window_client_frame_notify;
	client->frame_listener.private=client;
	if(!client->frame_listening){
		client->frame_generation=1;
		if((r=display_frame_listen(client->device->display,&client->frame_listener))!=0){
			free(client->activity_history);
			client->activity_history=NULL;
			return r;
		}
		client->frame_listening=true;
		newly_listened=true;
	}
	if((r=window_client_activity_set(client,WINDOW_ACTIVITY_CREATED))!=0){
		if(newly_listened){
			display_frame_unlisten(&client->frame_listener);
			client->frame_listening=false;
		}
		free(client->activity_history);
		client->activity_history=NULL;
		return r;
	}
	return window_client_frame_clock_publish(client,NULL);
}

int window_client_activity_update(window_client*client,bool visible,bool focused){
	int r;
	if(!client->activity||client->activity==WINDOW_ACTIVITY_DESTROYED)return 0;
	if(client->activity==WINDOW_ACTIVITY_RESUMED&&(!visible||!focused))
		if((r=window_client_activity_set(client,WINDOW_ACTIVITY_PAUSED))!=0)return r;
	if(!visible){
		if(window_activity_draws(client->activity))
			return window_client_activity_set(client,WINDOW_ACTIVITY_STOPPED);
		return 0;
	}
	if(!window_activity_draws(client->activity))
		if((r=window_client_activity_set(client,WINDOW_ACTIVITY_STARTED))!=0)return r;
	return focused?window_client_activity_set(client,WINDOW_ACTIVITY_RESUMED):0;
}

int window_client_activity_finish(window_client*client){
	int r;
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	if(window_activity_finish_test_error)return window_activity_finish_test_error;
#endif
	if(!client->activity)return 0;
	if(client->activity!=WINDOW_ACTIVITY_DESTROYED){
		if((r=window_client_activity_update(client,false,false))!=0)return r;
		r=window_client_activity_set(client,WINDOW_ACTIVITY_DESTROYED);
		if(r)return r;
	}
	if(client->frame_listening){
		display_frame_unlisten(&client->frame_listener);
		client->frame_listening=false;
	}
	if(client->frame_clock_property){
		ipcbus_kproperty_destroy(client->frame_clock_property);
		client->frame_clock_property=NULL;
	}
	return 0;
}

int window_method_request_frame(window_request*request){
	window_client*client=request->client;
	display_frame_state state;
	uint64_t generation,cookie,earliest=0;
	uint64_t request_serial;
	int r;
	if(client->activity&&!window_activity_draws(client->activity))return EAGAIN;
	if((r=window_arg_require(window_arg_uint(request,"generation",UINT64_MAX,&generation)))!=0)return r;
	if((r=window_arg_require(window_arg_uint(request,"cookie",UINT64_MAX,&cookie)))!=0)return r;
	if((r=window_arg_uint(request,"earliestNs",UINT64_MAX,&earliest))&&r!=ENOENT)return r;
	mutex_lock_uninterruptible(&client->frame_lock);
	if(!client->frame_listening){
		client->frame_listener.notify=window_client_frame_notify;
		client->frame_listener.private=client;
		if(!client->frame_generation)client->frame_generation=1;
		if((r=display_frame_listen(client->device->display,&client->frame_listener))!=0)
			goto out;
		client->frame_listening=true;
	}
	if((r=display_frame_get(client->device->display,&state))!=0)goto out;
	if(!state.connected||state.error){r=state.error?state.error:ENODEV;goto out;}
	if(!generation)generation=client->frame_generation;
	/*
	 * The client may have drained its event queue just before an activity
	 * transition advanced the clock.  Rebind that stale request to the
	 * current activity generation instead of making the LVGL loop die on a
	 * benign invalidation.
	 */
	if(generation!=client->frame_generation)generation=client->frame_generation;
	if(client->frame_pending){r=EALREADY;goto out;}
	/* Publish the pending bit before arming the listener: software clocks may
	 * grant from the delayed work immediately after this call returns. */
	client->frame_cookie=cookie;
	client->frame_pending=true;
	request_serial=++client->frame_request_serial;
	if((r=display_frame_request(&client->frame_listener,state.generation,cookie,earliest))!=0){
		client->frame_pending=false,client->frame_cookie=0;
		goto out;
	}
	client->frame_display_generation=state.generation;
	mutex_unlock(&client->frame_lock);
	/* A display callback may run here and invalidate the request. */
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	if(window_frame_request_test_hook)window_frame_request_test_hook(client);
#endif
	mutex_lock_uninterruptible(&client->frame_lock);
	if(request_serial!=client->frame_request_serial||!client->frame_pending||
		client->frame_cookie!=cookie){
		display_frame_cancel(&client->frame_listener,cookie);
		window_reply_uint(request,"generation",client->frame_generation);
		r=0;
		goto out;
	}
	window_reply_uint(request,"generation",client->frame_generation);
	if(client->activity)
		(void)window_client_frame_clock_publish_locked(client,&state);
	out:
	mutex_unlock(&client->frame_lock);
	return r;
}

int window_method_cancel_frame(window_request*request){
	window_client*client=request->client;
	uint64_t cookie;
	int r;
	if((r=window_arg_require(window_arg_uint(request,"cookie",UINT64_MAX,&cookie)))!=0)return r;
	mutex_lock_uninterruptible(&client->frame_lock);
	if(client->frame_pending&&client->frame_cookie==cookie){
		window_client_frame_cancel_locked(client);
		if(client->frame_clock_property)
			(void)window_client_frame_clock_publish_locked(client,NULL);
	}
	mutex_unlock(&client->frame_lock);
	return 0;
}

int window_method_activity_ack(window_request*request){
	window_client*client=request->client;
	uint64_t revision;
	bool reset=false;
	int r;
	if((r=window_arg_require(window_arg_uint(request,"revision",INT64_MAX,&revision)))!=0)return r;
	if((r=window_arg_bool(request,"reset",&reset))&&r!=ENOENT)return r;
	if(!client->activity_property)return ENODEV;
	if(!revision||revision<client->activity_ack||revision>client->activity_revision)return ESTALE;
	if(revision==client->activity_ack)return 0;
	if(!reset&&revision!=client->activity_ack+1)return EINVAL;
	client->activity_ack=revision;
	window_device_manager_activity_ack(client,revision,reset);
	return 0;
}
