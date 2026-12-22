/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-output-hotplug-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/task/sync.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/seat.h>
#include"../../video/window/device-private.h"

static display_device hotplug_display;
static mutex hotplug_lock;
static void*hotplug_pixels;
static window_client *hotplug_client;
static unsigned hotplug_index;
static unsigned hotplug_previous_index=UINT_MAX;

static int hotplug_call(window_client*client,window_method_fn method,bool create){
	ipcbus_writer args;
	const void*data;
	size_t length;
	window_request request={.device=client->device,.client=client};
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(create){
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,32);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,32);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_BGRA8888);
		ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,true);
	}
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(request.replying){
		const void*reply_data; size_t reply_length;
		(void)ipcbus_writer_finish(&request.reply,&reply_data,&reply_length);
		ipcbus_writer_fini(&request.reply);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static int hotplug_call_bool(
	window_client*client,window_method_fn method,const char*key,bool value
){
	ipcbus_writer args;
	const void*data;
	size_t length;
	window_request request={.device=client->device,.client=client};
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,key);
	ipcbus_write_bool(&args,value);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(request.replying){
		const void*reply_data;
		size_t reply_length;
		(void)ipcbus_writer_finish(&request.reply,&reply_data,&reply_length);
		ipcbus_writer_fini(&request.reply);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static int hotplug_call_create_id(window_client*client,uint32_t id){
	ipcbus_writer args;
	const void*data;
	size_t length;
	window_request request={.device=client->device,.client=client};
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"width");ipcbus_write_int(&args,32);
	ipcbus_write_key(&args,"height");ipcbus_write_int(&args,32);
	ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_BGRA8888);
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,id);
	ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,true);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_create(&request);
	}
	if(request.replying){
		const void*reply_data;
		size_t reply_length;
		(void)ipcbus_writer_finish(&request.reply,&reply_data,&reply_length);
		ipcbus_writer_fini(&request.reply);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static uint64_t hotplug_event_serial(window_client*client){
	uintn_t flags;
	uint64_t serial;
	if(!client)return 0;
	flags=spinlock_lock_irqsave(&client->event_lock);
	serial=client->next_serial;
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	return serial;
}

static unsigned hotplug_event_count(window_client*client){
	uintn_t flags;
	unsigned count;
	if(!client)return 0;
	flags=spinlock_lock_irqsave(&client->event_lock);
	count=client->event_count;
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	return count;
}

static int hotplug_flush(device*dev,const area*dirty){
	(void)dev,(void)dirty;
	return 0;
}

static int hotplug_unregister_worker(void*arg){
	return display_device_unregister(arg);
}

static const display_ops hotplug_ops={.flush=hotplug_flush};
static display_driver hotplug_driver={
	.driver={.id="window-output-hotplug-test",.type=DRIVER_DISPLAY},
	.ops=&hotplug_ops,
};
static device hotplug_device={
	.id="window-output-hotplug-test",
	.driver=&hotplug_driver.driver,
	.data=&hotplug_display,
	.status=DEVICE_STARTED,
};

/* Explicit integration fixture: publish a real software output on demand. */
static int hotplug_add(ipcbus_kcall*call,void*opaque){
	static const display_mode mode={
		.width=640,.height=480,.stride=2560,
		.buffer_length=1228800,.format=FORMAT_BGRA8888,
	};
	void *pixels;
	int r;
	(void)call,(void)opaque;
	r = mutex_lock(&hotplug_lock);
	if (r)
		return -r;
	if (hotplug_display.registered)
		r = EALREADY;
	else {
		pixels = zalloc(mode.buffer_length);
		if (!pixels) {
			r = ENOMEM;
			goto out;
		}
		r = display_device_set_identity(&hotplug_display,"hotplug:test",
			DISPLAY_ENDPOINT_ROLE_EXTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
		if(!r)r = display_device_init(&hotplug_display, &hotplug_device, pixels,
			mode.buffer_length, &mode, 1, 0);
		if (r)
			free(pixels);
		else {
			hotplug_pixels = pixels;
			window_device *windowdev;

			windowdev = window_device_find(&hotplug_device);
			if (!windowdev)
				r = ENODEV;
			else {
				hotplug_index = windowdev->index;
				if(hotplug_previous_index!=UINT_MAX&&hotplug_index!=hotplug_previous_index)
					r=EFAULT;
				if(!r)r = window_client_create(windowdev, 99, 0, 0, 0, 0,
					AUX_ROLE_NONE, NULL, &hotplug_client);
				if(!r)r=hotplug_call(hotplug_client,window_method_create,true);
				if(!r)r=hotplug_call(hotplug_client,window_method_manager_claim,false);
				if(!r&&hotplug_client->staging.buffer)
					memset(hotplug_client->staging.buffer,0x5a,hotplug_client->staging.buffer_size);
				if(!r)r=hotplug_call(hotplug_client,window_method_present,false);
				unsigned event_count=0;
				if(!r){
					uintn_t event_flags=spinlock_lock_irqsave(&hotplug_client->event_lock);
					event_count=hotplug_client->event_count;
					spinlock_unlock_irqrestore(&hotplug_client->event_lock,event_flags);
				}
				if(!r)r=window_seat_set_pointer_position(windowdev->seat,8,8);
				if(!r){
					uintn_t flags=spinlock_lock_irqsave(&hotplug_client->event_lock);
					bool routed=hotplug_client->event_count>event_count;
					spinlock_unlock_irqrestore(&hotplug_client->event_lock,flags);
					if(!routed)r=EFAULT;
				}
				if(!r)log_debug("window-output-hotplug: attached surface/present/input destination passed");
			}
			if (r) {
				if (hotplug_client) {
					window_client_close(hotplug_client);
					hotplug_client = NULL;
				}
				(void)display_device_unregister(&hotplug_display);
				free(hotplug_pixels);
				hotplug_pixels = NULL;
			}
		}
	}
out:
	mutex_unlock(&hotplug_lock);
	return -r;
}

static int hotplug_remove(ipcbus_kcall*call,void*opaque){
	window_device *windowdev;
	window_client *stale;
	task *worker=NULL;
	unsigned event_count;
	int present_result;
	int input_result;
	int join_result;
	int r;
	(void)call,(void)opaque;
	if((r=mutex_lock(&hotplug_lock))!=0)return -r;
	windowdev=window_device_find(&hotplug_device);
	stale=windowdev&&hotplug_client?
		window_client_find(windowdev,hotplug_client->id,hotplug_client->bus):NULL;
	if(!stale){
		r=ENOENT;
		goto out;
	}
	worker=task_create_kernel_ex("window-output-unregister",
		hotplug_unregister_worker,&hotplug_display,TASK_PRIORITY_DEFAULT,false);
	if(!worker){
		r=ENOMEM;
		goto release_stale;
	}
	r=task_start(worker);
	if(r){
		task_free(worker);
		worker=NULL;
		goto release_stale;
	}
	selftest_wait_loop("output revoke disables its window registry"){
		if(!window_device_registry_is_registered(windowdev))break;
		task_yield();
	}
	selftest_wait_loop("output revoke closes its stale window client"){
		bool closing;
		uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		closing=stale->closing;
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
		if(closing)break;
		task_yield();
	}
	/* Ignore input queued before revoke began; only post-revoke input matters. */
	event_count=hotplug_event_count(stale);
	present_result=hotplug_call(stale,window_method_present,false);
	/* The unregister worker frees the seat under this lock. */
	mutex_lock_uninterruptible(&windowdev->endpoint_lifetime_lock);
	input_result=windowdev->seat?window_seat_set_pointer_position(windowdev->seat,8,8):ENODEV;
	mutex_unlock(&windowdev->endpoint_lifetime_lock);
	if(!present_result){
		log_error("window-output-hotplug: stale Present was accepted");
		r=EFAULT;
	}
	if(input_result!=ENODEV){
		log_error("window-output-hotplug: stale input was not rejected (result=%d)",
			input_result);
		r=EFAULT;
	}
	if(hotplug_event_count(stale)!=event_count){
		log_error("window-output-hotplug: stale client was not revoked (present=%d input=%d events=%u/%u)",
			present_result,input_result,hotplug_event_count(stale),event_count);
		r=EFAULT;
	}
	if(!r)log_info("window-output-hotplug: stale Present and input rejected (input-status=%d)",
		input_result);
	window_client_put(stale);
	stale=NULL;
	join_result=task_join(worker,NULL);
	worker=NULL;
	if(join_result&&!r)r=join_result;
	if (window_device_find(&hotplug_device))
		r = EFAULT;
	hotplug_previous_index=hotplug_index;
	hotplug_client=NULL;
	if(!r)log_info("window-output-hotplug: revoke stale client and index reuse passed");
	free(hotplug_pixels);
	hotplug_pixels = NULL;
	goto out;
release_stale:
	window_client_put(stale);
	stale=NULL;
	hotplug_client=NULL;
out:
	if(worker)(void)task_join(worker,NULL);
	mutex_unlock(&hotplug_lock);
	return -r;
}

static void window_output_move_report(
	const window_device*source,const window_device*target,
	uint32_t source_window_id,uint32_t target_window_id,
	bool source_revoked,uint64_t source_events,uint64_t target_events
){
	log_info("window-output-move: moved source=%u target=%u window=%u/%u revoked=%u source-events=%llu target-events=%llu",
		source->index,target->index,source_window_id,target_window_id,
		source_revoked?1U:0U,(unsigned long long)source_events,
		(unsigned long long)target_events);
}

/* Exercise a surface handoff while retaining an independent source observer. */
static int window_output_move(ipcbus_kcall*call,void*opaque){
	uint64_t source_bus=ipcbus_kcall_bus(call);
	uint64_t target_bus=source_bus;
	window_device *source=NULL,*target=NULL;
	window_client *source_client=NULL,*source_observer=NULL,*target_client=NULL,*found=NULL;
	size_t cursor=0;
	unsigned source_id=0,target_id=0;
	uint32_t source_window_id=0;
	uint64_t observer_before=0,observer_after=0,target_before=0,target_after=0;
	bool source_revoked=false;
	int r=0;
	(void)call,(void)opaque;
	source=window_device_acquire_next_output(&cursor);
	target=window_device_acquire_next_output(&cursor);
	if(!source||!target||source==target){
		log_error("window-output-move: no source/target outputs");
		r=ENODEV;
		goto out;
	}
	r=window_client_create(source,source_bus,0,0,0,0,AUX_ROLE_NONE,NULL,
		&source_client);
	if(!r)r=window_client_create(source,source_bus,0,0,0,0,AUX_ROLE_NONE,NULL,
		&source_observer);
	if(!r)r=window_client_create(target,target_bus,0,0,0,0,AUX_ROLE_NONE,NULL,
		&target_client);
	if(r){
		log_error("window-output-move: clients r=%d",r);
		goto out;
	}
	source_id=source_client->id,target_id=target_client->id;
	r=hotplug_call(source_client,window_method_create,true);
	if(r)goto move_error;
	r=hotplug_call(source_observer,window_method_create,true);
	if(r)goto move_error;
	source_window_id=source_client->window_id;
	r=hotplug_call_create_id(target_client,source_client->window_id);
	if(r)goto move_error;
	r=hotplug_call_bool(source_client,window_method_restack,"raise",true);
	if(r)goto move_error;
	r=hotplug_call_bool(source_observer,window_method_restack,"raise",true);
	if(r)goto move_error;
	r=hotplug_call_bool(target_client,window_method_restack,"raise",true);
	if(r)goto move_error;
	if(source_client->staging.buffer)
		memset(source_client->staging.buffer,0x2a,source_client->staging.buffer_size);
	if(source_observer->staging.buffer)
		memset(source_observer->staging.buffer,0x11,source_observer->staging.buffer_size);
	if(target_client->staging.buffer)
		memset(target_client->staging.buffer,0x7c,target_client->staging.buffer_size);
	r=hotplug_call(source_client,window_method_present,false);
	if(r)goto move_error;
	r=hotplug_call(source_observer,window_method_present,false);
	if(r)goto move_error;
	r=hotplug_call(target_client,window_method_present,false);
	if(r)goto move_error;
	observer_before=hotplug_event_serial(source_observer);
	target_before=hotplug_event_serial(target_client);
	/* Commit the handoff by closing the source grant before target input. */
	window_client_close(source_client);
	source_client=NULL;
	found=window_client_find(source,source_id,source_bus);
	if(found){
		log_error("window-output-move: source grant still found");
		window_client_put(found);
		r=EFAULT;
		goto out;
	}
	source_revoked=true;
	r=window_seat_set_pointer_position(target->seat,8,8);
	if(r){
		log_error("window-output-move: target input r=%d",r);
		goto move_error;
	}
	target_after=hotplug_event_serial(target_client);
	observer_after=hotplug_event_serial(source_observer);
	if(observer_after!=observer_before){
		r=EFAULT;
		goto move_error;
	}
	if(target_after<=target_before){
		r=EFAULT;
		goto move_error;
	}
	found=window_client_find(target,target_id,target_bus);
	if(!found){
		r=EFAULT;
		goto move_error;
	}
	if(target_client->window_id!=source_window_id){
		window_client_put(found);
		r=EFAULT;
		goto out;
	}
	window_client_put(found);
	window_output_move_report(
		source,target,source_window_id,target_client->window_id,source_revoked,
		observer_after-observer_before,target_after-target_before
	);
	r=0;
	goto out;
move_error:
	log_error("window-output-move: failed r=%d source=%llu/%llu target=%llu/%llu ids=%u/%u",
		r,(unsigned long long)observer_before,(unsigned long long)observer_after,
		(unsigned long long)target_before,(unsigned long long)target_after,
		source_id,target_id);
out:
	if(source_client)window_client_close(source_client);
	if(source_observer)window_client_close(source_observer);
	if(target_client)window_client_close(target_client);
	if(source)window_device_release_output(source);
	if(target)window_device_release_output(target);
	return -r;
}

/* Hand the added output's manager claim to the test. */
static int hotplug_release_manager(ipcbus_kcall*call,void*opaque){
	int r;
	(void)call,(void)opaque;
	if((r=mutex_lock(&hotplug_lock))!=0)return -r;
	r=hotplug_client?hotplug_call(hotplug_client,window_method_manager_release,false):ENOENT;
	mutex_unlock(&hotplug_lock);
	return -r;
}

/* Hold or resume event delivery on the first output, so a test can fill a queue. */
static int window_output_events(ipcbus_kcall*call,void*opaque){
	size_t cursor=0;
	bool pause=opaque!=NULL;
	window_device*windowdev=window_device_acquire_next_output(&cursor);
	(void)call;
	if(!windowdev)return -ENODEV;
	__atomic_store_n(&windowdev->test_events_paused,pause,__ATOMIC_RELEASE);
	if(!pause){
		uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		for(window_client*client=windowdev->clients;client;client=client->next)
			if(!client->closing)(void)queue_work(system_wq,&client->event_work);
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	}
	window_device_release_output(windowdev);
	return 0;
}

static int window_output_hotplug_selftest(void){
	ipcbus_kmethod*add=NULL,*remove=NULL,*move=NULL;
	ipcbus_kmethod*release=NULL,*pause=NULL,*resume=NULL;
	int r;
	mutex_init(&hotplug_lock,"window-output-hotplug-test");
	spinlock_init(&hotplug_device.lock);
	spinlock_init(&hotplug_device.tx_lock);
	r=ipcbus_kmethod_create("/test/window-output","Add",hotplug_add,NULL,&add);
	if(!r)r=ipcbus_kmethod_set_perm(add,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","Remove",hotplug_remove,NULL,&remove);
	if(!r)r=ipcbus_kmethod_set_perm(remove,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","Move",window_output_move,NULL,&move);
	if(!r)r=ipcbus_kmethod_set_perm(move,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","ReleaseManager",
		hotplug_release_manager,NULL,&release);
	if(!r)r=ipcbus_kmethod_set_perm(release,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","PauseEvents",
		window_output_events,&hotplug_lock,&pause);
	if(!r)r=ipcbus_kmethod_set_perm(pause,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","ResumeEvents",
		window_output_events,NULL,&resume);
	if(!r)r=ipcbus_kmethod_set_perm(resume,0,0,0700,NULL,0);
	if(r){
		if(resume)ipcbus_kmethod_destroy(resume);
		if(pause)ipcbus_kmethod_destroy(pause);
		if(release)ipcbus_kmethod_destroy(release);
		if(move)ipcbus_kmethod_destroy(move);
		if(remove)ipcbus_kmethod_destroy(remove);
		if(add)ipcbus_kmethod_destroy(add);
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(window_output_hotplug,"window-output-hotplug",
	"Late desktop output fixture",window_output_hotplug_selftest,SELFTEST_EXPLICIT);
