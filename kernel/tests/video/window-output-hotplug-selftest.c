/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/task/sync.h>
#include<kernel/interaction/input/input.h>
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
		for(size_t index=0;index<request.file_count;index++)file_unref(request.files[index]);
		ipcbus_writer_fini(&request.reply);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static int hotplug_flush(device*dev,const area*dirty){
	(void)dev,(void)dirty;
	return 0;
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
				if(!r)r = window_client_create(windowdev, 99, 0, &hotplug_client);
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
				if(!r)log_info("window-output-hotplug: attached surface/present/input destination passed");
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
	int r;
	(void)call,(void)opaque;
	if((r=mutex_lock(&hotplug_lock))!=0)return -r;
	r = display_device_unregister(&hotplug_display);
	if (!r) {
		if (window_device_find(&hotplug_device))
			r = EFAULT;
		hotplug_previous_index=hotplug_index;
		log_info("window-output-hotplug: revoke stale client and index reuse passed");
		hotplug_client = NULL;
		free(hotplug_pixels);
		hotplug_pixels = NULL;
	}
	mutex_unlock(&hotplug_lock);
	return -r;
}

static int window_output_hotplug_selftest(void){
	ipcbus_kmethod*add=NULL,*remove=NULL;
	int r;
	mutex_init(&hotplug_lock,"window-output-hotplug-test");
	spinlock_init(&hotplug_device.lock);
	spinlock_init(&hotplug_device.tx_lock);
	r=ipcbus_kmethod_create("/test/window-output","Add",hotplug_add,NULL,&add);
	if(!r)r=ipcbus_kmethod_set_perm(add,0,0,0700,NULL,0);
	if(!r)r=ipcbus_kmethod_create("/test/window-output","Remove",hotplug_remove,NULL,&remove);
	if(!r)r=ipcbus_kmethod_set_perm(remove,0,0,0700,NULL,0);
	if(r){
		if(remove)ipcbus_kmethod_destroy(remove);
		if(add)ipcbus_kmethod_destroy(add);
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(window_output_hotplug,"window-output-hotplug",
	"Late desktop output fixture",window_output_hotplug_selftest,SELFTEST_EXPLICIT);
