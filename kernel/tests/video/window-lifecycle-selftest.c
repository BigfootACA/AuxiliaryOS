/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-lifecycle-selftest"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/page.h>
#include<kernel/core/of-tree.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/firmware/table.h>
#include<kernel/firmware/smbios.h>
#include<kernel/video/window.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../video/window/device-private.h"
#include"../../video/window/seat-private.h"
#include"../../video/window/window-private.h"
#include"../../drivers/interaction/display/core/display/frame-private.h"

#ifdef CONFIG_FULL_SELFTEST
extern void window_client_frame_test_init(window_client*client);
extern void window_client_set_frame_request_test_hook(void(*hook)(window_client*client));
#endif

typedef struct window_lifecycle_fixture{
	display_device display;
	display_mode modes[2];
	device dev;
	window_device windowdev;
	area flushed;
	fdt32_t of_storage[256];
	fdt of_tree;
	ipcbus_kchannel*events;
	bool schedule_frame_locked,schedule_frame_unlocked;
	bool schedule_reset_locked,schedule_reset_unlocked;
	bool schedule_drop_locked,schedule_drop_unlocked;
	/* The window a first-frame notice is about, and the frame it could be read with then. */
	window*first_frame_window;
	uint64_t first_frame_read;
	uint8_t pixels[16*16*4];
}window_lifecycle_fixture;

static window_lifecycle_fixture*window_lifecycle_commit_fixture;

static int window_lifecycle_display_added(device*dev){
	(void)dev;
	return 0;
}

static void window_lifecycle_display_commit_done(
	device*dev,uint64_t cookie,uint64_t generation,int status
){
	window_lifecycle_fixture*f=window_lifecycle_commit_fixture;
	struct window_event event={.type=WINDOW_EVENT_COMMIT_DONE};
	if(f&&dev==&f->dev)
		(void)window_eink_commit_done(&f->windowdev,&event,cookie,generation,status);
}

static void window_lifecycle_display_notify(device*dev,uint32_t event){
	window_lifecycle_fixture*f=window_lifecycle_commit_fixture;
	uint64_t generation;
	window_info info;
	if(!f||dev!=&f->dev||!(event&DISPLAY_NOTIFY_FIRST_FRAME))return;
	generation=f->windowdev.manager_generation;
	window_device_manager_first_frame(&f->windowdev);
	if(f->windowdev.manager_generation!=generation&&f->first_frame_window&&
		!window_get_info(f->first_frame_window,&info))f->first_frame_read=info.frame;
}

static display_client window_lifecycle_display_client={
	.added=window_lifecycle_display_added,
	.notify=window_lifecycle_display_notify,
	.commit_done=window_lifecycle_display_commit_done,
};

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static void named_check(bool good,const char*message){
	check(good,message);
	if(good)log_debug("PASS: %s",message);
}
#define check_named named_check

static int call(window_client*client,window_method_fn method,unsigned arguments);
static int call_from(ipcbus_kcall*caller,window_client*client,window_method_fn method,unsigned arguments);

/*
 * A full root admin, real and effective uid 0, every capability and the admin
 * role, may claim the accessibility owner slot, and a caller that falls short of
 * that in one thing may not. The claim is judged by its own call; the call that
 * opens the client only stamps it, so each case opens and claims with one call.
 */
static void test_owner_full_admin_stamp(window_lifecycle_fixture*f){
	static const struct{
		const char*what;
		uint8_t role;
		uint32_t real,effective;
		uint64_t caps;
	}cases[]={
		{"a full root admin",AUX_ROLE_ADMIN,0,0,NS_CAP_FULL},
		{"an admin without CAP_SYS_ADMIN",AUX_ROLE_ADMIN,0,0,NS_CAP_FULL&~(1ULL<<NS_CAP_SYS_ADMIN)},
		{"an admin without CAP_SYS_PTRACE",AUX_ROLE_ADMIN,0,0,NS_CAP_FULL&~(1ULL<<NS_CAP_SYS_PTRACE)},
		{"an admin whose real uid is not root",AUX_ROLE_ADMIN,1000,0,NS_CAP_FULL},
		{"an admin whose effective uid is not root",AUX_ROLE_ADMIN,0,1000,NS_CAP_FULL},
		{"root with every capability and no role",AUX_ROLE_NONE,0,0,NS_CAP_FULL},
		{"a service with every capability",AUX_ROLE_SERVICE,0,0,NS_CAP_FULL},
	};
	static ipcbus_kcall opening;
	window_client*client=NULL;
	char what[96];
	int r;
	for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		opening=(ipcbus_kcall){.who={.role=cases[i].role,.ruid=cases[i].real,.uid=cases[i].effective,.caps=cases[i].caps}};
		r=window_client_create(&f->windowdev,40+i,3000+i,3000+i,0,0,cases[i].role,NULL,&client);
		if(r||!client){check(false,"a client to stamp from an opening call");continue;}
		window_client_set_owner(client,3000+i,3000+i,cases[i].effective,0,cases[i].role,&opening);
		snprintf(what,sizeof(what),"%s opened the client: it %s claim accessibility",cases[i].what,i?"cannot":"can");
		check(client->owner_full_admin==!i&&
			call_from(&opening,client,window_method_accessibility_claim,0)==(i?EPERM:0),what);
		window_device_accessibility_release_owner(client);
		window_client_close(client);
		client=NULL;
	}
	r=window_client_create(&f->windowdev,60,3100,3100,0,0,AUX_ROLE_ADMIN,NULL,&client);
	if(r||!client){check(false,"a client to stamp from no opening call");return;}
	check(!client->owner_full_admin&&call(client,window_method_accessibility_claim,0)==EPERM,
		"a client opened with no call, though its role is admin, is no full root admin and cannot claim accessibility");
	window_client_close(client);
}

#ifdef CONFIG_FULL_SELFTEST
static void test_ui_probe_create_failure(window_lifecycle_fixture*f){
	window_client*client=NULL;
	/* IPCBUS rejects the probe path after the constructor lists the client. */
	strlcpy(f->windowdev.path,"relative",sizeof(f->windowdev.path));
	log_debug("injecting an invalid UiProbe registration path");
	int r=window_client_create(&f->windowdev,11,1005,1005,0,1005,AUX_ROLE_NONE,NULL,&client);
	f->windowdev.path[0]=0;
	named_check(r==EINVAL&&!client&&!f->windowdev.clients&&!f->windowdev.retired&&
		!f->windowdev.client_count,"failed UiProbe registration drains the client and returns EINVAL");
	if(client)window_client_close(client);
}

static uint64_t close_probe_work_seq;

static void check_closed_probe(window_client*client){
	/* Keep the client alive while checking even if close queued more work. */
	bool waited=flush_work(&client->event_work);
	named_check(client->ui_state==WINDOW_UI_PROBE_CANCELLED&&!waited&&
		client->event_work.seq==close_probe_work_seq,
		"close revokes an unacknowledged UI probe without requeuing event work");
}

static void arm_close_probe(window_client*client){
	int r=ipcbus_kproperty_create_lazy(
		"/kernel/test-window-close","UiProbe",IPCBUS_PROP_READONLY,0444,
		NULL,window_client_ui_probe_read,client,&client->ui_probe_property
	);
	if(r){check(false,"close fixture registers a retained UI probe");return;}
	client->ui_budget_ns=1000000000U;
	window_client_queue_input_event(client,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_type=EV_KEY,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)flush_work(&client->event_work);
	named_check(client->ui_state==WINDOW_UI_PROBE_PENDING&&client->event_work.seq,
		"eligible input arms a retained UI probe before close");
	close_probe_work_seq=client->event_work.seq;
	client->close_test_check=check_closed_probe;
}

static void test_close_with_ui_probe(window_lifecycle_fixture*f){
	window_client*client=NULL;
	int r=window_client_create(&f->windowdev,10,1004,1004,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,1);
	if(!r)arm_close_probe(client);
	else check(false,"close fixture creates a window");
	if(client)window_client_close(client);
	check(!f->windowdev.client_count,"probe close frees the client");
}

static unsigned frame_interleave_calls;

static void frame_interleave_hook(window_client*client){
	display_device*display;
	display_frame_state stale;
	display=(display_device*)client->device->display->data;
	if(frame_interleave_calls++==0){
		display_frame_mode_changed(display);
		flush_work(&display->frame_clock->work);
		return;
	}
	/* Model a grant consumed by the display worker just before its callback
	 * observes the new display generation. */
	if(display_frame_get(client->device->display,&stale))return;
	stale.generation=client->frame_display_generation+1;
	display_frame_cancel(&client->frame_listener,client->frame_cookie);
	client->frame_listener.notify(&client->frame_listener,DISPLAY_FRAME_GRANT,
		&stale,client->frame_cookie);
}

static int frame_request_call(window_client*client,uint64_t generation,uint64_t cookie){
	window_request request={.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"generation");ipcbus_write_int(&args,(int64_t)generation);
	ipcbus_write_key(&args,"cookie");ipcbus_write_int(&args,(int64_t)cookie);
	// far off, so that the frame clock does not grant on its own in between
	ipcbus_write_key(&args,"earliestNs");ipcbus_write_int(&args,INT64_C(1)<<55);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_request_frame(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

static void test_frame_request_before_clock_change(window_lifecycle_fixture*f){
	static window_client client;
	uint64_t stale_generation;
	window_client_init(&client,&f->windowdev);
	client.activity=WINDOW_ACTIVITY_RESUMED;
	client.has_window=true,client.window_id=78;
	window_client_frame_test_init(&client);
	stale_generation=client.frame_generation;
	display_frame_mode_changed(&f->display);
	flush_work(&f->display.frame_clock->work);
	named_check(client.frame_generation!=stale_generation&&
		frame_request_call(&client,stale_generation,17)==0&&client.frame_pending,
		"RequestFrame retries after a clock change before the request is sent");
	mutex_lock_uninterruptible(&client.frame_lock);
	display_frame_cancel(&client.frame_listener,client.frame_cookie);
	client.frame_pending=false;
	mutex_unlock(&client.frame_lock);
	if(client.frame_listening)display_frame_unlisten(&client.frame_listener);
}

static void test_activity_finish_failure(window_lifecycle_fixture*f){
	window_client*client=NULL;
	int r=window_client_create(&f->windowdev,9,1003,1003,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,1);
	if(!r)r=window_client_activity_create(client);
	if(!r)r=window_client_activity_update(client,true,true);
	if(r){
		named_check(false,"activity property failure leaves the surface attached");
		if(client)window_client_close(client);
		return;
	}
	arm_close_probe(client);
	window_client_set_activity_finish_test_error(EIO);
	window_client_close(client);
	named_check(f->windowdev.retired!=NULL,
		"activity property failure keeps an exited client retryable");
	window_device_reap_retired_test(&f->windowdev);
	{
		bool retry_armed=f->windowdev.retired!=NULL&&
			delayed_work_pending(&f->windowdev.retired_reap_work);
		check(retry_armed,
			"detach-style cleanup keeps retry armed after a transient client failure");
		if(retry_armed)log_debug(
			"PASS: detach-style cleanup keeps retry armed after a transient client failure");
	}
	window_client_set_activity_finish_test_error(0);
	(void)flush_delayed_work(&f->windowdev.retired_reap_work);
	named_check(f->windowdev.retired==NULL&&f->windowdev.client_count==0,
		"a retired client is reaped after the activity property recovers");
}
static void test_frame_request_interleave(window_lifecycle_fixture*f){
	static window_client client;
	window_client_init(&client,&f->windowdev);
	client.activity=WINDOW_ACTIVITY_RESUMED;
	client.has_window=true,client.window_id=77;
	window_client_frame_test_init(&client);
	frame_interleave_calls=0;
	window_client_set_frame_request_test_hook(frame_interleave_hook);
	named_check(frame_request_call(&client,0,1)==0&&!client.frame_pending&&
		client.frame_generation==2&&client.frame_display_generation==2,
		"display change interleaving RequestFrame invalidates the old token");
	named_check(frame_request_call(&client,0,2)==0&&!client.frame_pending&&
		client.frame_generation==3&&client.frame_display_generation==3,
		"a stale grant clears the consumed demand and rotates its token");
	window_client_set_frame_request_test_hook(NULL);
	named_check(frame_request_call(&client,0,3)==0&&client.frame_pending,
		"a demand retries after deterministic display invalidation and stale grant");
	mutex_lock_uninterruptible(&client.frame_lock);
	display_frame_cancel(&client.frame_listener,client.frame_cookie);
	client.frame_pending=false;
	mutex_unlock(&client.frame_lock);
	if(client.frame_listening)display_frame_unlisten(&client.frame_listener);
	window_client_set_frame_request_test_hook(NULL);
}
#endif

static int window_lifecycle_flush(device*dev,const area*dirty){
	window_lifecycle_fixture*f=window_lifecycle_commit_fixture;
	// the capability fixtures use this driver too, and the boot logo draws on every display
	if(f&&dev==&f->dev&&dirty)f->flushed=*dirty;
	return 0;
}

static int window_lifecycle_set_mode(device *dev, const display_mode *mode)
{
	(void)dev;
	(void)mode;
	return 0;
}

static const display_ops window_lifecycle_ops = {
	.set_mode = window_lifecycle_set_mode,
	.flush = window_lifecycle_flush,
};
static display_driver window_lifecycle_driver={
	.driver={.id="window-lifecycle-selftest",.name="Window lifecycle self test",.type=DRIVER_DISPLAY},
	.ops=&window_lifecycle_ops,
};

/* The caller holds the same client reference as an in-flight bus request. */
static int call(window_client*client,window_method_fn method,unsigned arguments){
	return call_from(NULL,client,method,arguments);
}

static int call_from(ipcbus_kcall*caller,window_client*client,window_method_fn method,unsigned arguments){
	struct window_accessibility_node node={
		.id=1,.role=WINDOW_ACCESSIBILITY_ROLE_BUTTON,.name_length=5,
	};
	window_request request={.call=caller,.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(arguments==1){
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,77);
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_RGBA8888);
		ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,false);
	}else if(arguments==3){
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,78);
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_RGBA8888);
		ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,false);
		ipcbus_write_key(&args,"activity");ipcbus_write_bool(&args,true);
	}else if(arguments==4){
		ipcbus_write_key(&args,"full");ipcbus_write_bool(&args,true);
	}else if(arguments==2){
		ipcbus_write_key(&args,"nodes");ipcbus_write_blob(&args,&node,sizeof(node));
		ipcbus_write_key(&args,"text");ipcbus_write_blob(&args,"press",5);
	}else if(arguments==5){
		ipcbus_write_key(&args,"full");ipcbus_write_bool(&args,true);
		ipcbus_write_key(&args,"cookie");ipcbus_write_int(&args,1);
	}else if(arguments==6){
		ipcbus_write_key(&args,"cookie");ipcbus_write_int(&args,1);
	}else if(arguments==7){
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,77);
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_RGBA8888);
		ipcbus_write_key(&args,"capabilities");ipcbus_write_int(&args,
			WINDOW_WINDOW_CAPABILITY_RESIZE);
	}else if(arguments==8){
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,79);
		ipcbus_write_key(&args,"width");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"height");ipcbus_write_int(&args,4);
		ipcbus_write_key(&args,"format");ipcbus_write_int(&args,WINDOW_FORMAT_RGBA8888);
		ipcbus_write_key(&args,"visible");ipcbus_write_bool(&args,true);
		ipcbus_write_key(&args,"noInput");ipcbus_write_bool(&args,true);
		ipcbus_write_key(&args,"noKeyboardFocus");ipcbus_write_bool(&args,true);
	}
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

static void test_manager_window_reply_shape(window_client*manager){
	ipcbus_kcall owner_call={.who={.bus=manager->bus}};
	window_request request={
		.call=&owner_call,.device=manager->device,.client=manager,
	};
	ipcbus_writer args;
	const void*data=NULL;
	size_t length=0;
	ipcbus_view reply;
	int64_t birth,role;
	size_t births=0,roles=0;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");
	ipcbus_write_int(&args,manager->window_id);
	ipcbus_write_key(&args,"birth");
	ipcbus_write_int(&args,(int64_t)manager->birth);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_manager_window(&request);
	}
	if(!r&&!request.replying)r=EIO;
	if(!r){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&data,&length);
	}
	reply=ipcbus_view_root(data,length,NULL);
	for(size_t index=0;index<ipcbus_view_count(reply);index++){
		const char*key=ipcbus_view_key_at(reply,index,NULL);
		if(key&&!strcmp(key,"birth"))births++;
		if(key&&!strcmp(key,"role"))roles++;
	}
	check(!r&&ipcbus_value_check(data,length,NULL)==0&&
		ipcbus_view_type(reply)==IPCBUS_TYPE_MAP&&
		births==1&&roles==1&&
		ipcbus_view_int(ipcbus_view_get(reply,"birth"),&birth)&&
		ipcbus_view_int(ipcbus_view_get(reply,"role"),&role)&&
		birth==(int64_t)manager->birth&&role==(int64_t)manager->role,
		"ManagerWindow replies contain one valid birth and role field each");
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
}

static int manager_request_close(window_client*manager){
	ipcbus_kcall owner_call={.who={.bus=manager->bus}};
	window_request request={
		.call=&owner_call,.device=manager->device,.client=manager,
	};
	ipcbus_writer args;
	const void*data=NULL;
	size_t length=0;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"action");ipcbus_write_string(&args,"requestClose");
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,manager->window_id);
	ipcbus_write_key(&args,"birth");ipcbus_write_int(&args,(int64_t)manager->birth);
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_manager_action(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

static bool close_event_queued(window_client*client){
	bool queued;
	spinlock_lock(&client->event_lock);
	queued=client->event_count&&client->events[
		(client->event_tail+client->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE
	].type==WINDOW_EVENT_CLOSE_REQUEST;
	spinlock_unlock(&client->event_lock);
	return queued;
}

static bool layer_composited(window_client*client){
	display_layer_info info;
	return client->win&&!display_layer_get_info(client->win->layer,&info)&&info.state.visible;
}

static bool window_shown(window_client*client){
	window_info info;
	return client->win&&!window_get_info(client->win,&info)&&info.config.visible;
}

/* As the manager shows and focuses it: visibility first, then the activity policy. */
static int show_activity(window_client*client,bool shown){
	int r=window_set_visible(client->win,shown);
	return r?r:window_client_activity_update(client,shown,shown);
}

static void test_first_present_gate(window_lifecycle_fixture*f){
	window_client*client=NULL;
	int r=window_client_create(&f->windowdev,10,1004,1004,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,3);
	if(!r)r=show_activity(client,true);
	if(r){
		named_check(false,"an activity window is shown and resumed");
		if(client)window_client_close(client);
		return;
	}
	named_check(client->activity==WINDOW_ACTIVITY_RESUMED&&window_shown(client)&&
		!layer_composited(client),
		"a resumed window is not composited before its first Present");
	r=call(client,window_method_buffer,0);
	named_check(!r&&!layer_composited(client),"mapping the buffer does not compose it");
	r=call(client,window_method_present,4);
	named_check(!r&&layer_composited(client),"the first Present composites the window");
	r=show_activity(client,false);
	named_check(!r&&client->activity==WINDOW_ACTIVITY_STOPPED&&!layer_composited(client),
		"a hidden activity window stops");
	r=show_activity(client,true);
	named_check(!r&&client->activity==WINDOW_ACTIVITY_RESUMED&&window_shown(client)&&
		!layer_composited(client),
		"a window resumed after STOPPED waits for a new frame again");
	if(!r)r=call(client,window_method_buffer,0);
	if(!r)r=call(client,window_method_present,4);
	named_check(!r&&layer_composited(client),"the Present after remapping composites it again");
	window_client_close(client);
}

/* How often the manager was told of the scene since generation. */
static uint64_t manager_told(window_lifecycle_fixture*f,uint64_t generation){
	return f->windowdev.manager_generation-generation;
}

static void test_first_frame_notice(window_lifecycle_fixture*f){
	window_client*client=NULL;
	uint64_t generation;
	window_info info;
	/* Shown, then presented: how an app starts. */
	int r=window_client_create(&f->windowdev,12,1006,1006,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,3);
	if(!r)r=show_activity(client,true);
	if(!r)r=call(client,window_method_buffer,0);
	if(r){
		named_check(false,"the first-frame fixture shows a window");
		goto out;
	}
	f->first_frame_window=client->win;
	f->first_frame_read=0;
	generation=f->windowdev.manager_generation;
	r=call(client,window_method_present,4);
	named_check(!r&&manager_told(f,generation)==1&&f->first_frame_read,
		"the manager is told once of a shown window's first Present and can read its frame");
	generation=f->windowdev.manager_generation;
	r=call(client,window_method_present,4);
	if(!r)r=call(client,window_method_present,6);
	named_check(!r&&!manager_told(f,generation),"later Presents tell the manager nothing");
	r=show_activity(client,false);
	if(!r)r=show_activity(client,true);
	if(!r)r=call(client,window_method_buffer,0);
	if(!r)r=call(client,window_method_present,4);
	named_check(!r&&!manager_told(f,generation)&&!window_get_info(client->win,&info)&&info.frame>1,
		"a window hidden and shown again keeps its frames and needs no notice");
	r=window_resize(client->win,6,6);
	named_check(!r&&!window_get_info(client->win,&info)&&info.frame>1,
		"a resized window keeps its frames");
	f->first_frame_window=NULL;
	window_client_close(client);
	client=NULL;
	/* Presented, then shown: whichever counts the first frame tells of it, and only that one. */
	r=window_client_create(&f->windowdev,13,1007,1007,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,1);
	if(r){
		named_check(false,"the first-frame fixture creates a hidden window");
		goto out;
	}
	f->first_frame_window=client->win;
	f->first_frame_read=0;
	generation=f->windowdev.manager_generation;
	r=call(client,window_method_present,4);
	named_check(!r&&!layer_composited(client),"a hidden window's Present composites nothing");
	r=window_set_visible(client->win,true);
	if(!r)r=window_compositor_commit(f->windowdev.compositor);
	named_check(!r&&manager_told(f,generation)==1&&f->first_frame_read,
		"the manager is told once of a window presented before it is shown");
out:
	f->first_frame_window=NULL;
	if(client)window_client_close(client);
}

static void test_partial_present_content_failure(window_lifecycle_fixture*f){
	window_client*client=NULL;
	int r,second;
	f->windowdev.eink_capable=true;
	f->windowdev.eink_refresh_hz=1;
	f->windowdev.eink_update_ms=120;
	r=window_client_create(&f->windowdev,11,1005,1005,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,3);
	if(!r)r=show_activity(client,true);
	if(!r)r=call(client,window_method_buffer,0);
	if(r){
		named_check(false,"partial Present failure fixture creates an activity window");
		if(client)window_client_close(client);
		f->windowdev.eink_capable=false;
		return;
	}
	/* Let Info succeed, then make the content-pending visibility transition busy. */
	f->windowdev.compositor->committing=true;
	r=call(client,window_method_present,6);
	f->windowdev.compositor->committing=false;
	second=call(client,window_method_present,6);
	named_check(r==EBUSY&&!f->windowdev.eink_pending&&second==0,
		"a failed partial Present releases its provider token before the next request");
	window_eink_cancel_client(&f->windowdev,client);
	named_check(!f->windowdev.eink_pending,
		"partial Present cleanup releases the provider token after content failure");
	window_client_close(client);
	mutex_lock_uninterruptible(&f->windowdev.eink_lock);
	f->windowdev.eink_last_complete_ms=0;
	mutex_unlock(&f->windowdev.eink_lock);
	f->windowdev.eink_capable=false;
}

static void test_hidden_partial_present_token(window_lifecycle_fixture*f){
	window_client*client=NULL;
	int first,second;
	f->windowdev.eink_capable=true;
	f->windowdev.eink_refresh_hz=1;
	f->windowdev.eink_update_ms=120;
	mutex_lock_uninterruptible(&f->windowdev.eink_lock);
	f->windowdev.eink_last_complete_ms=0;
	mutex_unlock(&f->windowdev.eink_lock);
	first=window_client_create(&f->windowdev,12,1006,1006,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!first)first=call(client,window_method_create,1);
	if(!first)first=call(client,window_method_buffer,0);
	if(first){
		named_check(false,"hidden partial Present fixture creates a window");
		if(client)window_client_close(client);
		f->windowdev.eink_capable=false;
		return;
	}
	first=call(client,window_method_present,6);
	second=call(client,window_method_present,6);
	named_check(first==0&&second!=EBUSY,
		"a hidden partial Present does not strand the output token");
	window_eink_cancel_client(&f->windowdev,client);
	window_client_close(client);
	mutex_lock_uninterruptible(&f->windowdev.eink_lock);
	f->windowdev.eink_last_complete_ms=0;
	mutex_unlock(&f->windowdev.eink_lock);
	f->windowdev.eink_capable=false;
}

/* Invoke an owner-only method with a different sender, without a user bus. */
static int call_as_nonowner(window_client*client,window_method_fn method,pid_t pid){
	ipcbus_kcall kernel_call={.who={.pid=pid,.tgid=pid}};
	window_request request={
		.call=&kernel_call,.device=client->device,.client=client,
	};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

/*
 * The delivery work empties the queue these tests read, and holds the client
 * lock the manager only tries, answering EAGAIN until it is free.
 */
static void pause_events(window_lifecycle_fixture*f,bool pause){
	__atomic_store_n(&f->windowdev.test_events_paused,pause,__ATOMIC_RELEASE);
}

/* The manager's own window stands in for an application's. */
static void test_close_request(window_lifecycle_fixture*f){
	ipcbus_kcall owner={.who={.pid=1005,.tgid=1005}};
	window_client*client=NULL;
	int r=window_client_create(&f->windowdev,11,1005,1005,0,0,AUX_ROLE_NONE,NULL,&client);
	if(!r)r=call(client,window_method_create,7);
	if(!r)r=call(client,window_method_manager_claim,0);
	if(r){
		named_check(false,"a manager owns a window to close");
		if(client)window_client_close(client);
		return;
	}
	client->capabilities|=WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST;
	named_check(!manager_request_close(client)&&client->win&&close_event_queued(client),
		"a window that wants to be asked is asked and stays open");
	named_check(!manager_request_close(client)&&client->win,
		"closing again at once does not take the window away");
	named_check(call_as_nonowner(client,window_method_keep_open,2000)==EPERM&&client->close_requested,
		"only the owner answers a close request");
	named_check(!call_from(&owner,client,window_method_keep_open,0)&&!client->close_requested,
		"the owner keeps its window open");
	client->close_requested=1;
	named_check(!manager_request_close(client)&&!client->win,
		"a window whose owner does not answer is closed");
	if(!(r=call(client,window_method_create,7)))
		named_check(!manager_request_close(client)&&!client->win,
			"a window that did not ask for the question is closed at once");
	else named_check(false,"the window is created again");
	(void)call(client,window_method_manager_release,0);
	window_client_close(client);
}

static int close_client(void*arg){window_client_close(arg);return 0;}

static int close_owned_client(void*arg){
	window_client_close_owned(arg);
	return 0;
}

static int revoke_output(void*arg){
	window_device_revoke(arg);
	return 0;
}

typedef struct manager_window_lock_race{
	window_client*target;
	completion locked;
}manager_window_lock_race;

static int hold_window_control_lock(void*arg){
	manager_window_lock_race*race=arg;
	int r=mutex_lock(&race->target->control_lock);
	if(r){
		complete(&race->locked);
		return r;
	}
	complete(&race->locked);
	task_msleep(300);
	mutex_unlock(&race->target->control_lock);
	return 0;
}

static int call_manager_window(window_client*manager,uint32_t id,uint64_t birth){
	window_request request={.device=manager->device,.client=manager};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");
	ipcbus_write_int(&args,id);
	ipcbus_write_key(&args,"birth");
	ipcbus_write_int(&args,(int64_t)birth);
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_manager_window(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

static void manager_window_busy_snapshot_test(window_client*manager,window_client*target){
	manager_window_lock_race race={.target=target};
	task*worker;
	uint64_t started,elapsed;
	int r,start_r;
	completion_init(&race.locked,"manager-window-lock");
	worker=task_create_kernel_ex(
		"manager-window-lock",hold_window_control_lock,&race,TASK_PRIORITY_DEFAULT,false
	);
	start_r=worker?task_start(worker):ENOMEM;
	check(start_r==0,"manager lock fixture starts");
	if(start_r){
		if(worker)task_free(worker);
		return;
	}
	(void)wait_for_completion_uninterruptible(&race.locked);
	started=timer_read_milliseconds();
	r=call_manager_window(manager,target->window_id,target->birth);
	elapsed=timer_read_milliseconds()-started;
	check(r==EAGAIN&&elapsed<200U,
		"manager window snapshots return EAGAIN instead of waiting on a client lock");
	(void)task_join(worker,NULL);
}

/* As the bus calls the method for its reader, with the number the answer gives under key. */
static int lock_call(
	window_client*client,window_method_fn method,const char*action,const window_client*target,
	bool locked,const char*key,int64_t*number
){
	ipcbus_kcall caller={.who={.bus=client->bus,.role=AUX_ROLE_ACCESSIBILITY}};
	window_request request={.call=&caller,.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(target){
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,target->window_id);
	}
	if(action){
		ipcbus_write_key(&args,"action");ipcbus_write_string(&args,action);
		ipcbus_write_key(&args,"birth");ipcbus_write_int(&args,(int64_t)target->birth);
		ipcbus_write_key(&args,"locked");ipcbus_write_bool(&args,locked);
	}
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(!r&&key){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&data,&length);
		if(!r&&!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(data,length,NULL),key),number))r=EINVAL;
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

typedef struct lock_window_race{
	window_client*client;
	int result;
	bool done;
}lock_window_race;

static int recreate_lock_window(void*arg){
	lock_window_race*race=arg;
	for(unsigned i=0;i<256&&!race->result;i++){
		mutex_lock_uninterruptible(&race->client->control_lock);
		race->result=call(race->client,window_method_destroy,0);
		mutex_unlock(&race->client->control_lock);
		task_yield();
		mutex_lock_uninterruptible(&race->client->control_lock);
		if(!race->result)race->result=call(race->client,window_method_create,1);
		mutex_unlock(&race->client->control_lock);
		task_yield();
	}
	__atomic_store_n(&race->done,true,__ATOMIC_RELEASE);
	return 0;
}

/* The lock is the manager's word, whatever becomes of its window and of the manager. */
static void test_output_lock(window_lifecycle_fixture*f,window_client*manager,window_client*lock){
	lock_window_race race={.client=lock};
	window_client*app=NULL;
	task*worker;
	int64_t windows=-1;
	unsigned reads=0,leaks=0,counted=0;
	int r=window_client_create(&f->windowdev,11,1005,1005,0,0,AUX_ROLE_NONE,NULL,&app);
	if(!r)r=call(app,window_method_create,3);
	if(!r)r=call(lock,window_method_create,1);
	if(!r)r=lock_call(manager,window_method_manager_claim,NULL,NULL,false,NULL,NULL);
	if(!r)r=lock_call(manager,window_method_accessibility_claim,NULL,NULL,false,"windows",&windows);
	named_check(!r&&windows==2,"an unlocked output counts both windows for the accessibility owner");
	if(r)goto out;
	named_check(lock_call(app,window_method_manager_action,"setLocked",app,true,NULL,NULL)==EPERM&&
		!lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL),
		"only the manager locks the output");
	r=lock_call(manager,window_method_manager_action,"setLocked",lock,true,NULL,NULL);
	named_check(!r&&lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL)==ENOENT&&
		!lock_call(manager,window_method_accessibility_window,NULL,lock,false,NULL,NULL),
		"the manager locks the output behind a window not shown yet");
	worker=task_create_kernel_ex(
		"window-lock-race",recreate_lock_window,&race,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		named_check(false,"the lock window fixture starts");
		goto out;
	}
	while(!__atomic_load_n(&race.done,__ATOMIC_ACQUIRE)){
		if(lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL)!=ENOENT)leaks++;
		if(lock_call(manager,window_method_accessibility_status,NULL,NULL,false,"windows",&windows)||
			windows>1)counted++;
		reads++;
		task_yield();
	}
	(void)task_join(worker,NULL);
	named_check(!race.result&&reads&&!leaks&&!counted,
		"no window behind the lock is read or counted while the lock screen's goes and comes");
	r=lock_call(manager,window_method_manager_release,NULL,NULL,false,NULL,NULL);
	if(!r)r=lock_call(app,window_method_manager_claim,NULL,NULL,false,NULL,NULL);
	named_check(!r&&lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL)==ENOENT,
		"the output stays locked under the next manager");
	named_check(lock_call(app,window_method_manager_action,"setLocked",app,false,NULL,NULL)==ESTALE&&
		lock_call(app,window_method_manager_action,"setLocked",lock,false,NULL,NULL)==ESTALE&&
		lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL)==ENOENT,
		"which does not unlock it from another window, nor from one made since by the lock screen");
	r=lock_call(app,window_method_manager_action,"setLocked",lock,true,NULL,NULL);
	named_check(!r&&lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL)==ENOENT&&
		!lock_call(manager,window_method_accessibility_window,NULL,lock,false,NULL,NULL),
		"but gives it a new lock screen");
	if(!r)r=lock_call(app,window_method_manager_action,"setLocked",lock,false,NULL,NULL);
	if(!r)r=lock_call(manager,window_method_accessibility_status,NULL,NULL,false,"windows",&windows);
	named_check(!r&&windows==2&&!lock_call(manager,window_method_accessibility_window,NULL,app,false,NULL,NULL),
		"which unlocks it");
out:
	window_device_accessibility_release_owner(manager);
	if(manager->manager)(void)call(manager,window_method_manager_release,0);
	if(app)window_client_close(app);
	if(lock->has_window)(void)call(lock,window_method_destroy,0);
}

typedef struct lock_input_fixture{
	window_seat*seat;
	window_client*manager,*app,*lock,*overlay;
	input_dev keyboard,mouse,touch,pen,gamepad;
}lock_input_fixture;

/* With no channel to send them on, a client's events stay in its queue. */
static unsigned lock_input_events(window_client*client,uint32_t type){
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&client->event_lock);
	for(unsigned index=0;index<client->event_count;index++)
		if(client->events[(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE].type==type)count++;
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	return count;
}

/*
 * Sends what is queued for a client, or loses it with an error. Says whether
 * it was lost just once, or not at all without one. Works while the delivery
 * is paused, as it is for the test of the lock input.
 */
static bool send_events(window_client*client,int error){
	unsigned failed=client->event_test_sends_failed;
	bool paused=__atomic_exchange_n(&client->device->test_events_paused,false,__ATOMIC_ACQ_REL);
	client->event_test_send_error=error;
	(void)queue_work(system_wq,&client->event_work);
	(void)flush_work(&client->event_work);
	/* Were it to queue itself again, this would wait for that. */
	(void)flush_work(&client->event_work);
	client->event_test_send_error=0;
	__atomic_store_n(&client->device->test_events_paused,paused,__ATOMIC_RELEASE);
	return client->event_test_sends_failed-failed==(error?1U:0U);
}

/* What a client got that asks something of it, whatever the device. */
static unsigned lock_input_got(window_client*client){
	static const uint32_t types[]={
		WINDOW_EVENT_KEYBOARD_KEY,WINDOW_EVENT_POINTER_ENTER,WINDOW_EVENT_POINTER_MOTION,WINDOW_EVENT_POINTER_BUTTON,
		WINDOW_EVENT_TOUCH_DOWN,WINDOW_EVENT_TOUCH_MOTION,WINDOW_EVENT_TOUCH_UP,WINDOW_EVENT_GESTURE,
		WINDOW_EVENT_STYLUS_DOWN,WINDOW_EVENT_STYLUS_MOTION,WINDOW_EVENT_STYLUS_UP,WINDOW_EVENT_GAMEPAD,
		WINDOW_EVENT_DEVICE_INPUT,WINDOW_EVENT_IME_KEY,WINDOW_EVENT_ACCESSIBILITY_ACTION,
	};
	unsigned count=0;
	for(size_t index=0;index<ARRAY_SIZE(types);index++)count+=lock_input_events(client,types[index]);
	return count;
}

/* Whether a client got what lock_input_all does, on every device. */
static bool lock_input_got_all(window_client*client){
	return lock_input_events(client,WINDOW_EVENT_KEYBOARD_KEY)&&lock_input_events(client,WINDOW_EVENT_POINTER_BUTTON)&&
		lock_input_events(client,WINDOW_EVENT_TOUCH_DOWN)&&lock_input_events(client,WINDOW_EVENT_STYLUS_DOWN)&&
		lock_input_events(client,WINDOW_EVENT_GAMEPAD);
}

static void lock_input_forget(lock_input_fixture*t){
	window_client*clients[]={t->manager,t->app,t->lock};
	for(size_t index=0;index<ARRAY_SIZE(clients);index++){
		uintn_t flags=spinlock_lock_irqsave(&clients[index]->event_lock);
		clients[index]->event_count=0;
		spinlock_unlock_irqrestore(&clients[index]->event_lock,flags);
	}
}

static int lock_input_route(lock_input_fixture*t,input_dev*device,uint16_t type,uint16_t code,int32_t value){
	return window_seat_route_input(t->seat,device,&(input_event_data){.type=type,.code=code,.value=value});
}

static int lock_input_key(lock_input_fixture*t,int32_t value){
	int r=lock_input_route(t,&t->keyboard,EV_KEY,KEY_A,value);
	return r?r:lock_input_route(t,&t->keyboard,EV_SYN,SYN_REPORT,0);
}

static int lock_input_button(lock_input_fixture*t,int32_t value){
	int r=lock_input_route(t,&t->mouse,EV_KEY,BTN_LEFT,value);
	return r?r:lock_input_route(t,&t->mouse,EV_SYN,SYN_REPORT,0);
}

/* A new finger at x,1, or lifted with id -1. One already down moves there with 0: a driver names a contact once. */
static int lock_input_touch(lock_input_fixture*t,int32_t id,int32_t x){
	int r=lock_input_route(t,&t->touch,EV_ABS,ABS_MT_SLOT,0);
	if(!r&&id)r=lock_input_route(t,&t->touch,EV_ABS,ABS_MT_TRACKING_ID,id);
	if(!r&&id>=0)r=lock_input_route(t,&t->touch,EV_ABS,ABS_MT_POSITION_X,x);
	if(!r&&id>=0)r=lock_input_route(t,&t->touch,EV_ABS,ABS_MT_POSITION_Y,1);
	return r?r:lock_input_route(t,&t->touch,EV_SYN,SYN_REPORT,0);
}

/* A pen at x,1, with its tip down or up. */
static int lock_input_pen(lock_input_fixture*t,int32_t tip,int32_t x){
	int r=lock_input_route(t,&t->pen,EV_KEY,BTN_TOOL_PEN,1);
	if(!r)r=lock_input_route(t,&t->pen,EV_ABS,ABS_X,x);
	if(!r)r=lock_input_route(t,&t->pen,EV_ABS,ABS_Y,1);
	if(!r)r=lock_input_route(t,&t->pen,EV_KEY,BTN_TOUCH,tip);
	return r?r:lock_input_route(t,&t->pen,EV_SYN,SYN_REPORT,0);
}

static int lock_input_gamepad(lock_input_fixture*t,int32_t value){
	int r=lock_input_route(t,&t->gamepad,EV_KEY,BTN_SOUTH,value);
	return r?r:lock_input_route(t,&t->gamepad,EV_SYN,SYN_REPORT,0);
}

/* All that is down goes up, and down again with new contacts. */
static int lock_input_all(lock_input_fixture*t,int32_t id){
	int r=lock_input_key(t,0);
	if(!r)r=lock_input_button(t,0);
	if(!r)r=lock_input_touch(t,-1,0);
	if(!r)r=lock_input_pen(t,0,2);
	if(!r)r=lock_input_gamepad(t,0);
	if(!r)r=lock_input_key(t,1);
	if(!r)r=lock_input_button(t,1);
	if(!r)r=lock_input_touch(t,id,2);
	if(!r)r=lock_input_pen(t,1,2);
	return r?r:lock_input_gamepad(t,1);
}

/* The manager's own ways to a window: the named action, or with none a back gesture of the given one. */
static int lock_input_inject(lock_input_fixture*t,window_client*target,const char*action,uint32_t back){
	ipcbus_kcall caller={.who={.bus=t->manager->bus}};
	window_request request={.call=&caller,.device=t->manager->device,.client=t->manager};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(!action){
		ipcbus_write_key(&args,"window");ipcbus_write_int(&args,target->window_id);
		ipcbus_write_key(&args,"gesture");ipcbus_write_int(&args,1);
		ipcbus_write_key(&args,"revision");ipcbus_write_int(&args,(int64_t)target->navigation_revision);
		ipcbus_write_key(&args,"action");ipcbus_write_int(&args,back);
		ipcbus_write_key(&args,"edge");ipcbus_write_int(&args,WINDOW_GESTURE_EDGE_LEFT);
		ipcbus_write_key(&args,"progress");ipcbus_write_int(&args,0);
	}else{
		ipcbus_write_key(&args,"action");ipcbus_write_string(&args,action);
		ipcbus_write_key(&args,"id");ipcbus_write_int(&args,target->window_id);
		if(!strcmp(action,"injectInput")){
			ipcbus_write_key(&args,"birth");ipcbus_write_int(&args,(int64_t)target->birth);
			ipcbus_write_key(&args,"sourceKind");ipcbus_write_int(&args,WINDOW_INPUT_SOURCE_GAMEPAD);
			ipcbus_write_key(&args,"sourceBustype");ipcbus_write_int(&args,BUS_VIRTUAL);
			ipcbus_write_key(&args,"sourceVendor");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"sourceProduct");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"sourceVersion");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"inputType");ipcbus_write_int(&args,EV_KEY);
			ipcbus_write_key(&args,"inputCode");ipcbus_write_int(&args,BTN_SOUTH);
			ipcbus_write_key(&args,"inputValue");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"timestampMs");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"sequence");ipcbus_write_int(&args,1);
		}else{
			ipcbus_write_key(&args,"focusSerial");ipcbus_write_int(&args,(int64_t)t->seat->focus_generation);
		}
		if(!strncmp(action,"ime",3)){
			ipcbus_write_key(&args,"client");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"field");ipcbus_write_int(&args,1);
			ipcbus_write_key(&args,"generation");
			ipcbus_write_int(&args,(int64_t)t->manager->ime_generation+!strcmp(action,"imeArm"));
		}
		if(!strcmp(action,"imeArm")){
			ipcbus_write_key(&args,"overlay");ipcbus_write_int(&args,t->overlay->window_id);
			ipcbus_write_key(&args,"ready");ipcbus_write_bool(&args,true);
			ipcbus_write_key(&args,"route");ipcbus_write_string(&args,"none");
		}else if(strcmp(action,"injectInput")){
			ipcbus_write_key(&args,"code");ipcbus_write_int(&args,KEY_A);
			ipcbus_write_key(&args,!strcmp(action,"imeKey")?"shift":"pressed");ipcbus_write_bool(&args,true);
		}
	}
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=action?window_method_manager_action(&request):window_method_manager_back(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

/* An input method's key, from an overlay armed for the target. */
static int lock_input_ime(lock_input_fixture*t,window_client*target){
	int r=lock_input_inject(t,target,"imeArm",0);
	return r?r:lock_input_inject(t,target,"imeKey",0);
}

static int lock_input_devices(lock_input_fixture*t){
	int r;
	t->keyboard.name="window-lock-keyboard",t->keyboard.kind=INPUT_DEVICE_KEYBOARD;
	t->mouse.name="window-lock-mouse",t->mouse.kind=INPUT_DEVICE_MOUSE,t->mouse.properties=INPUT_PROP_POINTER;
	t->touch.name="window-lock-touch",t->touch.kind=INPUT_DEVICE_TOUCHSCREEN;
	r=input_set_capability(&t->keyboard,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&t->mouse,EV_KEY,BTN_LEFT);
	if(!r)r=input_mt_init_slots(&t->touch,1,INPUT_MT_DIRECT);
	if(!r)r=input_set_abs_params(&t->touch,ABS_MT_POSITION_X,0,15,0,0,0);
	if(!r)r=input_set_abs_params(&t->touch,ABS_MT_POSITION_Y,0,15,0,0,0);
	t->pen.name="window-lock-pen",t->pen.kind=INPUT_DEVICE_TABLET,t->pen.properties=INPUT_PROP_DIRECT;
	t->gamepad.name="window-lock-gamepad",t->gamepad.kind=INPUT_DEVICE_GAMEPAD;
	if(!r)r=input_set_capability(&t->pen,EV_KEY,BTN_TOOL_PEN);
	if(!r)r=input_set_capability(&t->pen,EV_KEY,BTN_TOUCH);
	if(!r)r=input_set_abs_params(&t->pen,ABS_X,0,15,0,0,0);
	if(!r)r=input_set_abs_params(&t->pen,ABS_Y,0,15,0,0,0);
	if(!r)r=input_set_capability(&t->gamepad,EV_KEY,BTN_SOUTH);
	if(!r)r=window_seat_add_input(t->seat,&t->keyboard);
	if(!r)r=window_seat_add_input(t->seat,&t->mouse);
	if(!r)r=window_seat_add_input(t->seat,&t->touch);
	if(!r)r=window_seat_add_input(t->seat,&t->pen);
	return r?r:window_seat_add_input(t->seat,&t->gamepad);
}

/* A screen reader's press of the target's button. */
static int lock_input_action(lock_input_fixture*t,window_client*target){
	ipcbus_kcall caller={.who={.bus=t->manager->bus,.role=AUX_ROLE_ACCESSIBILITY}};
	window_request request={.call=&caller,.device=t->manager->device,.client=t->manager};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,target->window_id);
	ipcbus_write_key(&args,"windowGeneration");
	ipcbus_write_int(&args,(int64_t)target->device->accessibility_generation);
	ipcbus_write_key(&args,"generation");
	ipcbus_write_int(&args,(int64_t)target->accessibility_snapshot_generation);
	ipcbus_write_key(&args,"node");ipcbus_write_int(&args,1);
	ipcbus_write_key(&args,"action");ipcbus_write_int(&args,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE);
	ipcbus_write_map_end(&args);
	if(!(r=ipcbus_writer_finish(&args,&data,&length))){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_accessibility_action(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
}

static lock_input_fixture*lock_input_race;
static bool lock_input_fill;
static int lock_input_race_result;

/* The lock comes while an input is on its way to its client, with the seat's queue full or not. */
static void lock_input_overtake(window_client*client){
	lock_input_fixture*t=lock_input_race;
	int r=0;
	(void)client;
	window_client_set_input_test_hook(NULL);
	/* This is the seat's dispatch, so what it queues stays queued. */
	for(unsigned index=0;lock_input_fill&&!r&&index<4096U;index++)r=lock_input_key(t,index&1U);
	if(lock_input_fill&&r!=EOVERFLOW)lock_input_race_result=r?r:ERANGE;
	r=window_client_set_locked(t->lock,true);
	if(r)lock_input_race_result=r;
}

/* Sends the application an input the lock overtakes, and leaves the output unlocked again. */
static int lock_input_overtaken(lock_input_fixture*t,unsigned source,bool fill,bool*kept,bool*cancelled){
	int r=lock_input_all(t,(int32_t)(10U+source)),sent=0,expected=0;
	lock_input_forget(t);
	lock_input_race=t,lock_input_fill=fill,lock_input_race_result=0;
	window_client_set_input_test_hook(lock_input_overtake);
	if(!r)switch(source){
	case 0:sent=lock_input_route(t,&t->keyboard,EV_KEY,KEY_A,0);break;
	case 1:sent=lock_input_inject(t,t->app,"injectInput",0);break;
	case 2:sent=lock_input_inject(t,t->app,NULL,WINDOW_GESTURE_ACTION_BACK_BEGIN),expected=EBUSY;break;
	default:sent=lock_input_action(t,t->app),expected=EBUSY;break;
	}
	window_client_set_input_test_hook(NULL);
	if(!r)r=lock_input_race_result;
	*kept=sent==expected&&!lock_input_got(t->app)&&!t->app->back_pending;
	*cancelled=lock_input_events(t->app,WINDOW_EVENT_KEYBOARD_FOCUS_OUT)&&
		lock_input_events(t->app,WINDOW_EVENT_POINTER_CANCEL)&&lock_input_events(t->app,WINDOW_EVENT_TOUCH_CANCEL)&&
		lock_input_events(t->app,WINDOW_EVENT_STYLUS_CANCEL)&&lock_input_events(t->app,WINDOW_EVENT_GAMEPAD_RESET);
	if(!r)r=window_client_set_locked(t->lock,false);
	return r?r:window_seat_set_keyboard_focus(t->seat,t->app->win);
}

/* Who sends an application something hears whether it is in a queue with no room, and the end of a back gesture is. */
static void test_input_queue_full(lock_input_fixture*t){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,.gesture={.kind=WINDOW_SEAT_GESTURE_RESET},
	};
	lock_input_forget(t);
	window_client_queue_event_data(t->app,&event);
	named_check(lock_input_action(t,t->app)==EOVERFLOW&&!lock_input_events(t->app,WINDOW_EVENT_ACCESSIBILITY_ACTION),
		"a screen reader hears that its action was not taken");
	event.gesture.kind=WINDOW_SEAT_GESTURE_UPDATE;
	while(t->app->event_count<WINDOW_EVENT_QUEUE_SIZE)window_client_queue_event_data(t->app,&event);
	named_check(!lock_input_inject(t,t->app,NULL,WINDOW_GESTURE_ACTION_BACK_CANCEL)&&
		t->app->event_count==WINDOW_EVENT_QUEUE_SIZE&&
		t->app->events[t->app->event_tail].gesture.kind==WINDOW_SEAT_GESTURE_RESET&&
		window_event_back_cancel(&t->app->events[(t->app->event_tail+t->app->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE]),
		"a full queue behind a gesture reset still takes the cancel of a back gesture");
	lock_input_forget(t);
	event.type=WINDOW_EVENT_FRAME;
	while(t->app->event_count<WINDOW_EVENT_QUEUE_SIZE)window_client_queue_event_data(t->app,&event);
	named_check(!lock_input_action(t,t->app)&&lock_input_events(t->app,WINDOW_EVENT_ACCESSIBILITY_ACTION)==1U,
		"an action that costs an older event is taken, and no failure to try again");
	lock_input_forget(t);
}

/* Whatever the lock overtakes on its way to a window stays out of it, and the cancels still get there. */
static void test_lock_input_race(lock_input_fixture*t){
	static const char*const sources[]={"a key","injected input","a back gesture","a screen reader's action"};
	char what[96];
	bool kept=false,cancelled=false;
	int r=lock_call(t->manager,window_method_accessibility_claim,NULL,NULL,false,NULL,NULL);
	struct window_accessibility_node*node=malloc(sizeof(*node));
	if(node){
		*node=(struct window_accessibility_node){
			.id=1,.role=WINDOW_ACCESSIBILITY_ROLE_BUTTON,
			.actions=WINDOW_ACCESSIBILITY_ACTION_BIT(WINDOW_ACCESSIBILITY_ACTION_ACTIVATE),
		};
		free(t->app->accessibility_nodes);
		t->app->accessibility_nodes=node,t->app->accessibility_node_count=1;
		t->app->accessibility_snapshot_generation=1;
	}else r=ENOMEM;
	named_check(!r&&!lock_input_action(t,t->app)&&lock_input_events(t->app,WINDOW_EVENT_ACCESSIBILITY_ACTION),
		"a screen reader's action reaches an application while the output is unlocked");
	for(unsigned source=0;!r&&source<ARRAY_SIZE(sources);source++){
		r=lock_input_overtaken(t,source,false,&kept,&cancelled);
		snprintf(what,sizeof(what),"%s the lock overtakes stays out of the application",sources[source]);
		named_check(!r&&kept&&cancelled,what);
	}
	if(!r)r=lock_input_overtaken(t,0,true,&kept,&cancelled);
	named_check(!r&&cancelled,"with the seat's queue full the application still hears that all it held is gone");
	test_input_queue_full(t);
	window_device_accessibility_release_owner(t->manager);
}

/* No input reaches a window behind the lock, be there a lock screen to take it or not. */
static void test_lock_input(window_lifecycle_fixture*f,window_client*manager,window_client*lock){
	static lock_input_fixture t;
	uint64_t serial;
	int r;
	memzero(&t,sizeof(t));
	t.manager=manager,t.lock=lock;
	f->windowdev.events=NULL;
	r=window_client_create(&f->windowdev,12,1006,1006,0,0,AUX_ROLE_NONE,NULL,&t.app);
	if(!r)r=call(t.app,window_method_create,3);
	if(!r)r=show_activity(t.app,true);
	if(!r)r=call(t.app,window_method_buffer,0);
	if(!r)r=call(t.app,window_method_present,4);
	if(!r)r=window_client_create(&f->windowdev,13,1007,1007,0,0,AUX_ROLE_NONE,NULL,&t.overlay);
	if(!r)r=call(t.overlay,window_method_create,8);
	if(!r)r=call(t.overlay,window_method_buffer,0);
	if(!r)r=call(t.overlay,window_method_present,4);
	if(!r)r=call(lock,window_method_create,1);
	if(!r)r=lock_call(manager,window_method_manager_claim,NULL,NULL,false,NULL,NULL);
	if(!r)r=window_seat_create(f->windowdev.compositor,window_device_seat_event,&f->windowdev,&t.seat);
	if(!r)f->windowdev.seat=t.seat;
	if(!r)r=lock_input_devices(&t);
	if(!r)r=window_seat_set_keyboard_focus(t.seat,t.app->win);
	if(!r)r=window_seat_set_pointer_position(t.seat,1,1);
	named_check(!r,"the lock input fixture starts");
	if(r)goto out;
	t.app->navigation_back_handler=true;
	(void)cancel_work_sync(&manager->event_work);
	(void)cancel_work_sync(&t.app->event_work);
	(void)cancel_work_sync(&lock->event_work);
	lock_input_forget(&t);
	r=lock_input_all(&t,1);
	named_check(!r&&lock_input_got_all(t.app),"an application gets its input while the output is unlocked");
	named_check(!lock_input_inject(&t,t.app,"injectKey",0)&&!lock_input_inject(&t,t.app,"injectInput",0)&&
		!lock_input_ime(&t,t.app)&&lock_input_events(t.app,WINDOW_EVENT_DEVICE_INPUT)&&
		lock_input_events(t.app,WINDOW_EVENT_IME_KEY),"and what the manager and an input method send it");
	lock_input_forget(&t);
	r=lock_call(manager,window_method_manager_action,"setLocked",lock,true,NULL,NULL);
	named_check(!r&&lock_input_events(t.app,WINDOW_EVENT_KEYBOARD_FOCUS_OUT)&&
		lock_input_events(t.app,WINDOW_EVENT_POINTER_CANCEL)&&lock_input_events(t.app,WINDOW_EVENT_TOUCH_CANCEL)&&
		lock_input_events(t.app,WINDOW_EVENT_STYLUS_CANCEL)&&lock_input_events(t.app,WINDOW_EVENT_GAMEPAD_RESET),
		"the lock takes the focus and all that is held down away from it");
	lock_input_forget(&t);
	r=lock_input_all(&t,2);
	if(!r)r=window_seat_set_keyboard_focus(t.seat,t.app->win);
	if(!r)r=lock_input_all(&t,3);
	named_check(!r&&!lock_input_got(t.app)&&!lock_input_got(lock),
		"no input reaches it before the lock screen shows, whatever has the focus");
	named_check(lock_input_got_all(manager),"the manager still sees all of it");
	named_check(lock_input_inject(&t,t.app,"injectKey",0)==EBUSY&&lock_input_inject(&t,t.app,"injectInput",0)==EBUSY&&
		lock_input_inject(&t,t.app,NULL,WINDOW_GESTURE_ACTION_BACK_BEGIN)==EBUSY&&
		lock_input_inject(&t,t.app,NULL,WINDOW_GESTURE_ACTION_BACK_COMMIT)==EBUSY&&!lock_input_got(t.app),
		"nor does the manager's own input or back gesture");
	named_check(lock_input_inject(&t,t.app,"imeArm",0)==EBUSY&&lock_input_inject(&t,t.app,"imeKey",0)==EBUSY&&
		!lock_input_got(t.app),"nor a key of the input method, armed for it or not");
	r=window_set_visible(lock->win,true);
	if(!r)r=call(lock,window_method_buffer,0);
	if(!r)r=call(lock,window_method_present,4);
	if(!r)r=window_raise(lock->win);
	if(!r)r=window_set_modal(lock->win,true);
	if(!r)r=window_seat_set_keyboard_focus(t.seat,lock->win);
	lock_input_forget(&t);
	if(!r)r=lock_input_all(&t,4);
	named_check(!r&&lock_input_got_all(lock)&&!lock_input_got(t.app),"the lock screen gets the input once it shows");
	named_check(!lock_input_ime(&t,lock)&&lock_input_events(lock,WINDOW_EVENT_IME_KEY)&&!lock_input_got(t.app),
		"and the keys of the input method");
	r=call(lock,window_method_destroy,0);
	if(!r)r=window_seat_set_keyboard_focus(t.seat,t.app->win);
	lock_input_forget(&t);
	if(!r)r=lock_input_all(&t,5);
	named_check(!r&&!lock_input_got(t.app),"nothing reaches the application when the lock screen is gone");
	r=call(lock,window_method_create,1);
	if(!r)r=lock_call(manager,window_method_manager_action,"setLocked",lock,true,NULL,NULL);
	if(!r)r=lock_input_all(&t,6);
	if(!r)r=window_seat_set_keyboard_focus(t.seat,t.app->win);
	if(!r)r=lock_call(manager,window_method_manager_action,"setLocked",lock,false,NULL,NULL);
	lock_input_forget(&t);
	if(!r)r=lock_input_touch(&t,0,3);
	named_check(!r&&!lock_input_got(t.app),"a finger down since before the unlock does not go on in the application");
	if(!r)r=lock_input_all(&t,7);
	named_check(!r&&lock_input_got_all(t.app)&&!lock_input_inject(&t,t.app,"injectKey",0)&&
		!lock_input_inject(&t,t.app,"injectInput",0)&&!lock_input_ime(&t,t.app),
		"the application has the focus and gets its input again after it");
	lock_input_forget(&t);
	t.app->focus_heard=false;
	if(!r&&!send_events(t.app,ENOMEM))r=ERANGE;
	named_check(!r&&!t.app->focus_heard&&t.app->event_overflow,"the event that it has the focus is lost in sending");
	r=lock_call(manager,window_method_manager_action,"setLocked",lock,true,NULL,NULL);
	serial=t.app->next_serial;
	named_check(!r&&!lock_input_events(t.app,WINDOW_EVENT_KEYBOARD_FOCUS_IN)&&send_events(t.app,0)&&
		!t.app->focus_heard&&t.app->next_serial==serial,"and the application is not told of it behind the lock");
	r=window_seat_set_keyboard_focus(t.seat,t.app->win);
	if(!r)r=lock_call(manager,window_method_manager_action,"setLocked",lock,false,NULL,NULL);
	named_check(!r,"the output is unlocked again");
	test_lock_input_race(&t);
out:
	if(t.seat){
		(void)window_seat_remove_input(t.seat,&t.keyboard);
		(void)window_seat_remove_input(t.seat,&t.mouse);
		(void)window_seat_remove_input(t.seat,&t.touch);
		(void)window_seat_remove_input(t.seat,&t.pen);
		(void)window_seat_remove_input(t.seat,&t.gamepad);
		f->windowdev.seat=NULL;
		(void)window_seat_destroy(t.seat);
	}
	if(manager->manager)(void)call(manager,window_method_manager_release,0);
	if(t.app)window_client_close(t.app);
	if(t.overlay)window_client_close(t.overlay);
	if(lock->has_window)(void)call(lock,window_method_destroy,0);
	f->windowdev.events=f->events;
}

/* How many of the events queued for a client are of the focus. */
static unsigned focus_queued(window_client*client){
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&client->event_lock);
	for(unsigned index=0;index<client->event_count;index++){
		uint32_t type=client->events[(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE].type;
		if(type==WINDOW_EVENT_KEYBOARD_FOCUS_IN||type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)count++;
	}
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	return count;
}

/* Fills the queue of a client until it has lost one of its focus events, and says whether that worked. */
static bool focus_crowded_out(window_client*client){
	unsigned before=focus_queued(client);
	for(unsigned index=0;index<=WINDOW_EVENT_QUEUE_SIZE&&focus_queued(client)==before;index++)
		window_client_queue_event(client,WINDOW_EVENT_COMMIT_DONE,0,0,index);
	return before&&focus_queued(client)==before-1U;
}

/* Whether what is queued for a client says this of the focus, once and for its activity now, or nothing with 0; it is sent then. */
static bool focus_heard(window_client*client,uint32_t type){
	unsigned count=0;
	bool good=true;
	uintn_t flags=spinlock_lock_irqsave(&client->event_lock);
	for(unsigned index=0;index<client->event_count;index++){
		const struct window_event*event=&client->events[(client->event_tail+index)%WINDOW_EVENT_QUEUE_SIZE];
		if(event->type!=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&event->type!=WINDOW_EVENT_KEYBOARD_FOCUS_OUT)continue;
		count++;
		good=good&&event->type==type&&event->cookie==client->activity_revision&&
			event->window_id==client->window_id&&event->input.seat_serial;
	}
	spinlock_unlock_irqrestore(&client->event_lock,flags);
	(void)queue_work(system_wq,&client->event_work);
	(void)flush_work(&client->event_work);
	return good&&count==(type?1U:0U);
}

/* Whether sending what is queued, none of it of the focus, tells the client this of it as one more event, and only once. */
static bool focus_told(window_client*client,bool focused){
	uint64_t serial=client->next_serial;
	bool told;
	if(focus_queued(client)||client->focus_heard==focused)return false;
	(void)queue_work(system_wq,&client->event_work);
	(void)flush_work(&client->event_work);
	told=client->focus_heard==focused&&client->next_serial==serial+1U;
	(void)queue_work(system_wq,&client->event_work);
	(void)flush_work(&client->event_work);
	return told&&client->next_serial==serial+1U;
}

/* The manager moves the focus first and changes the activity after it: a window hears of the focus all the same. */
static void test_focus_follows_activity(window_lifecycle_fixture*f){
	window_client*app=NULL,*other=NULL;
	window_seat*seat=NULL;
	uint64_t serial;
	int r;
	f->windowdev.events=NULL;
	r=window_client_create(&f->windowdev,14,1008,1008,0,0,AUX_ROLE_NONE,NULL,&app);
	if(!r)r=call(app,window_method_create,3);
	if(!r)r=window_client_create(&f->windowdev,15,1009,1009,0,0,AUX_ROLE_NONE,NULL,&other);
	if(!r)r=call(other,window_method_create,1);
	if(!r)r=window_seat_create(f->windowdev.compositor,window_device_seat_event,&f->windowdev,&seat);
	if(!r)f->windowdev.seat=seat;
	if(!r)r=window_set_visible(app->win,true);
	if(!r)r=window_set_visible(other->win,true);
	if(!r)r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r,"the focus fixture starts");
	if(r)goto out;
	(void)cancel_work_sync(&app->event_work);
	(void)focus_heard(app,0);
	r=window_seat_set_keyboard_focus(seat,app->win);
	named_check(!r&&focus_heard(app,0),"a window that has not resumed is not told it has the focus");
	r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"it is told once it resumes");
	r=window_client_activity_update(app,true,false);
	if(!r)r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,0),"and not again when it resumes with the focus it had");
	r=window_seat_set_keyboard_focus(seat,other->win);
	if(!r)r=window_client_activity_update(app,true,false);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_OUT),
		"the loss of the focus outlives the pause right after it");
	r=window_seat_set_keyboard_focus(seat,app->win);
	if(!r)r=window_seat_set_keyboard_focus(seat,other->win);
	if(!r)r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,0),"a focus gone before the window resumed is not told at all");
	r=window_seat_set_keyboard_focus(seat,app->win);
	if(!r)r=window_client_activity_update(app,true,false);
	named_check(!r&&focus_heard(app,0),"a focus not yet told waits while the window is paused");
	r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"and is told when it resumes");
	/* From here on the full queue loses what the window was to hear. */
	r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r&&focus_crowded_out(app)&&!focus_queued(app),"a full queue loses the event that the focus is gone");
	r=window_client_activity_update(app,true,false);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_OUT),"and the window is told so when it pauses");
	r=window_client_activity_update(app,true,true);
	if(!r)r=window_seat_set_keyboard_focus(seat,app->win);
	named_check(!r&&focus_crowded_out(app)&&!focus_queued(app),"a full queue loses the event that the window has the focus");
	r=window_client_activity_update(app,true,false);
	named_check(!r&&focus_heard(app,0),"which still waits while the window is paused");
	r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"and is told when it resumes");
	r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_OUT),"the window hears that it lost the focus");
	r=window_seat_set_keyboard_focus(seat,app->win);
	if(!r)r=window_seat_set_keyboard_focus(seat,other->win);
	if(!r)r=window_seat_set_keyboard_focus(seat,app->win);
	named_check(!r&&focus_queued(app)==3U&&focus_crowded_out(app),"a full queue loses the first of three focus moves");
	r=window_client_activity_update(app,true,false);
	if(!r)r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"and a window that heard none of them is told of the last");
	/* Without a change of the activity, or a window that has none, only the next sending can tell. */
	(void)focus_heard(other,0);
	r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r&&focus_crowded_out(app)&&focus_told(app,false),"a window that stays resumed is told of the loss it missed");
	named_check(focus_crowded_out(other)&&focus_told(other,true),"a window without an activity is told of the focus it missed");
	r=window_seat_set_keyboard_focus(seat,app->win);
	named_check(!r&&focus_crowded_out(other)&&focus_told(other,false),"and of the loss it missed");
	named_check(focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"a window that missed nothing is told as ever");
	/* A send that fails loses all that was queued. */
	(void)focus_heard(other,0);
	r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r&&focus_queued(app)==1U&&send_events(app,ENOMEM)&&!focus_queued(app)&&app->focus_heard&&app->event_overflow,
		"a send that fails loses the event that the focus is gone, and is not tried again");
	named_check(send_events(app,ENOMEM)&&!focus_queued(app)&&app->focus_heard&&app->event_overflow,"nor is the next that fails");
	named_check(focus_told(app,false)&&!app->event_overflow,"the one that does not tells the window of the loss, and that it missed events");
	named_check(focus_queued(other)==1U&&send_events(other,ENOMEM)&&focus_told(other,true)&&!other->event_overflow,
		"a window without an activity is told of the focus a send lost");
	r=window_seat_set_keyboard_focus(seat,app->win);
	named_check(!r&&focus_queued(app)==1U&&send_events(app,ENOMEM)&&!app->focus_heard,"a send loses the event that the window has the focus");
	r=window_client_activity_update(app,true,false);
	named_check(!r&&focus_heard(app,0)&&!app->focus_heard,"which waits while the window is paused");
	r=window_client_activity_update(app,true,true);
	named_check(!r&&focus_heard(app,WINDOW_EVENT_KEYBOARD_FOCUS_IN),"and is told when it resumes");
	window_client_queue_event(app,WINDOW_EVENT_FRAME_OPPORTUNITY,0,0,1);
	named_check(send_events(app,ENOMEM)&&app->event_frame_lost&&app->focus_heard,"a frame opportunity lost in sending is known to be");
	(void)focus_heard(other,WINDOW_EVENT_KEYBOARD_FOCUS_OUT);
	r=window_seat_set_keyboard_focus(seat,other->win);
	named_check(!r&&focus_queued(other)==1U,"a window about to go is to hear of the focus");
	r=call(other,window_method_destroy,0);
	named_check(!r&&!focus_queued(other)&&!focus_told(other,true),"and hears no more of it once it is gone");
	other->focus_heard=true;
	serial=other->next_serial;
	named_check(send_events(other,0)&&other->next_serial==serial,"a seat that has said nothing of the focus is no news");
	other->focus_heard=false;
out:
	if(seat){
		f->windowdev.seat=NULL;
		(void)window_seat_destroy(seat);
	}
	if(app)window_client_close(app);
	if(other)window_client_close(other);
	f->windowdev.events=f->events;
}

static task*start_close(window_client*client){
	task*worker=task_create_kernel_ex("window-close-race",close_client,client,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

static bool wait_closed(window_client*client){
	selftest_wait_loop("window client publishes its closed state"){
		uintn_t flags=spinlock_lock_irqsave(&client->event_lock);
		bool closed=client->closed;
		spinlock_unlock_irqrestore(&client->event_lock,flags);
		if(closed)return true;
		task_yield();
	}
}

static bool owner_is(window_lifecycle_fixture*f,window_client*client){
	const void*owner=NULL;
	return !display_scanout_get(&f->dev,&owner,NULL,0)&&owner==client;
}

static void check_eink_capability_snapshot(window_lifecycle_fixture*f){
	window_request request={.device=&f->windowdev};
	ipcbus_writer args;
	const void*args_data,*reply_data;
	size_t args_length,reply_length;
	ipcbus_view value;
	int64_t features,waveform_modes;
	bool temperature_supported;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&args_data,&args_length);
	if(!r){
		request.args=ipcbus_view_root(args_data,args_length,NULL);
		r=window_method_caps(&request);
	}
	if(!r&&request.replying){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&reply_data,&reply_length);
	}
	value=!r?ipcbus_view_root(reply_data,reply_length,NULL):(ipcbus_view){0};
	check_named(!r&&ipcbus_view_int(ipcbus_view_get(value,"features"),&features)&&
		(features&WINDOW_FEATURE_EINK)&&!(features&WINDOW_FEATURE_SAFE_AREA),
		"E-ink capabilities do not alias the safe-area feature bit");
	check_named(!r&&ipcbus_view_int(ipcbus_view_get(value,"waveformModes"),&waveform_modes)&&
		waveform_modes==0,"E-ink capabilities advertise no unsupported waveform modes");
	check_named(!r&&ipcbus_view_bool(ipcbus_view_get(value,"temperatureSupported"),&temperature_supported)&&
		!temperature_supported,"E-ink capabilities mark temperature as unsupported without a provider");
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
}

static void check_tv_capability_snapshot(window_lifecycle_fixture*f){
	window_request request={.device=&f->windowdev};
	const void*data;
	size_t length;
	ipcbus_view value;
	int64_t features;
	enum display_sink_type previous=f->display.sink_type;
	f->display.sink_type=DISPLAY_SINK_TELEVISION;
	check_named(window_method_caps(&request)==0&&request.replying,
		"TV sink Caps request reaches the production window path");
	if(request.replying){
		ipcbus_write_map_end(&request.reply);
		check_named(ipcbus_writer_finish(&request.reply,&data,&length)==0,
			"TV sink Caps reply is complete");
		value=ipcbus_view_root(data,length,NULL);
		check_named(ipcbus_view_int(ipcbus_view_get(value,"features"),&features)&&
			(features&WINDOW_FEATURE_EXTERNAL_OUTPUT)&&
			(features&WINDOW_FEATURE_TV_SINK),
			"TV sink capability is advertised to GUI clients");
		ipcbus_writer_fini(&request.reply);
	}
	f->display.sink_type=previous;
}

typedef struct window_cap_output{
	display_device display;
	display_mode mode;
	device dev;
	window_device*windowdev;
	uint8_t pixels[4*4*4];
}window_cap_output;

typedef struct window_cap_inputs{
	input_dev touch;
	input_dev stylus;
	bool touch_registered;
	bool stylus_registered;
}window_cap_inputs;

static int window_cap_output_init(
	window_cap_output*output,const char*id,const char*key
){
	int r;
	memzero(output,sizeof(*output));
	output->mode=(display_mode){
		.id=0,.width=4,.height=4,.stride=16,
		.buffer_length=sizeof(output->pixels),.format=FORMAT_BGRA8888,
	};
	output->dev=(device){0};
	strlcpy(output->dev.id,id,sizeof(output->dev.id));
	output->dev.driver=&window_lifecycle_driver.driver;
	output->dev.data=&output->display;
	output->dev.status=DEVICE_STARTED;
	r=display_device_set_identity(&output->display,key,
		DISPLAY_ENDPOINT_ROLE_EXTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
	if(!r)r=display_device_init(&output->display,&output->dev,
		output->pixels,sizeof(output->pixels),&output->mode,1,0);
	if(!r)output->windowdev=window_device_find(&output->dev);
	if(r)return r;
	return output->windowdev?0:ENODEV;
}

static void window_cap_output_destroy(window_cap_output*output){
	if(output->display.registered)(void)display_device_unregister(&output->display);
	output->windowdev=NULL;
}

static bool window_cap_features(window_device*windowdev,uint32_t*features){
	window_request request={.device=windowdev};
	const void*data;
	size_t length;
	ipcbus_view value;
	int64_t feature;
	int r=window_method_caps(&request);
	if(!r&&request.replying){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&data,&length);
		if(!r){
			value=ipcbus_view_root(data,length,NULL);
			if(ipcbus_view_int(ipcbus_view_get(value,"features"),&feature))
				*features=(uint32_t)feature;
			else r=EINVAL;
		}
		ipcbus_writer_fini(&request.reply);
	}
	return r==0;
}

static uint8_t window_firmware_checksum(const void*data,size_t size){
	const uint8_t*bytes=data;
	uint8_t sum=0;
	for(size_t index=0;index<size;index++)sum+=bytes[index];
	return sum;
}

static size_t window_chassis_records(uint8_t*records,uint8_t chassis){
	size_t at=0;
	records[at++]=3,records[at++]=6,records[at++]=0,records[at++]=0;
	records[at++]=1,records[at++]=chassis;
	memcpy(records+at,"Panel\0\0",7),at+=7;
	records[at++]=127,records[at++]=4,records[at++]=1,records[at++]=0;
	records[at++]=0,records[at++]=0;
	return at;
}

static firmware_table*window_chassis_fixture(uint8_t chassis){
	uint8_t records[32];
	size_t size=window_chassis_records(records,chassis);
	smbios3_entry entry={0};
	memcpy(entry.anchor,"_SM3_",5);
	entry.length=sizeof(entry),entry.major=3,entry.minor=6,entry.revision=1;
	entry.maximum_size=size;
	entry.checksum=0-window_firmware_checksum(&entry,sizeof(entry));
	return firmware_table_capture_smbios(&entry,sizeof(entry),records,size);
}

static bool window_cap_form_factor(window_device*windowdev,uint32_t*form_factor){
	window_request request={.device=windowdev};
	const void*data;
	size_t length;
	ipcbus_view value;
	int64_t form;
	int r=window_method_caps(&request);
	if(!r&&request.replying){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&data,&length);
		if(!r){
			value=ipcbus_view_root(data,length,NULL);
			if(ipcbus_view_int(ipcbus_view_get(value,"formFactor"),&form)&&
				form>=0&&form<=UINT32_MAX)*form_factor=(uint32_t)form;
			else r=EINVAL;
		}
		ipcbus_writer_fini(&request.reply);
	}
	return r==0;
}

static void test_laptop_form_factor(void){
	firmware_table*saved=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	firmware_table*fixture=window_chassis_fixture(0x09);
	window_cap_output*output=NULL;
	uint32_t form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
	bool replaced=false;
	if(fixture&&firmware_table_replace(fixture)==0)replaced=true;
	check_named(replaced,"publish a laptop SMBIOS fixture for Caps classification");
	if(replaced){
		output=zalloc(sizeof(*output));
		if(output&&window_cap_output_init(output,"window-cap-laptop","cap:laptop")==0){
			output->display.sink_type=DISPLAY_SINK_UNSPECIFIED;
			check_named(window_cap_form_factor(output->windowdev,&form_factor)&&
				form_factor==WINDOW_FORM_FACTOR_DESKTOP,
				"an internal laptop chassis reports a desktop form factor");
			output->display.sink_type=DISPLAY_SINK_EXTERNAL;
			form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
			check_named(window_cap_form_factor(output->windowdev,&form_factor)&&
				form_factor==WINDOW_FORM_FACTOR_UNKNOWN,
				"an external output ignores the laptop chassis classification");
		}else check(false,"create a laptop Caps output fixture");
	}
	if(output){
		window_cap_output_destroy(output);
		free(output);
	}
	if(fixture)firmware_table_unref(fixture);
	if(saved)check(firmware_table_replace(saved)==0,"restore the SMBIOS source after Caps classification");
	else (void)firmware_table_remove(FIRMWARE_TABLE_SMBIOS3);
	firmware_table_unref(saved);
}

static void test_output_input_capabilities(void){
	window_cap_output*left=zalloc(sizeof(*left));
	window_cap_output*right=zalloc(sizeof(*right));
	static window_cap_inputs inputs;
	uint32_t left_features=0,right_features=0;
	int r=0;
	memzero(&inputs,sizeof(inputs));
	if(!left||!right){
		check(false,"allocate per-output capability fixtures");
		free(left);free(right);
		return;
	}
	r=window_cap_output_init(left,"window-cap-left","cap:left");
	if(!r)r=window_cap_output_init(right,"window-cap-right","cap:right");
	if(!r){
		inputs.touch=(input_dev){
			.name="window-cap-touch",.kind=INPUT_DEVICE_TOUCHSCREEN,
		};
		inputs.stylus=(input_dev){
			.name="window-cap-stylus",.kind=INPUT_DEVICE_TABLET,
		};
		r=input_set_capability(&inputs.stylus,EV_KEY,BTN_TOOL_PEN);
		if(!r)r=input_register_device(&inputs.touch);
		inputs.touch_registered=!r;
		if(!r){
			r=input_register_device(&inputs.stylus);
			inputs.stylus_registered=!r;
		}
	}
	if(!r)r=window_input_bind_output(&inputs.touch,left->windowdev->index);
	if(!r)r=window_input_bind_output(&inputs.stylus,left->windowdev->index);
	if(!r)check_named(
		window_cap_features(left->windowdev,&left_features)&&
		window_cap_features(right->windowdev,&right_features)&&
		(left_features&WINDOW_FEATURE_TOUCH_INPUT)&&
		(left_features&WINDOW_FEATURE_STYLUS_INPUT)&&
		!(right_features&WINDOW_FEATURE_TOUCH_INPUT)&&
		!(right_features&WINDOW_FEATURE_STYLUS_INPUT),
		"bound touch and stylus capabilities belong only to their output");
	if(!r){
		r=window_input_bind_output(&inputs.touch,right->windowdev->index);
		if(!r)check_named(
			window_cap_features(left->windowdev,&left_features)&&
			window_cap_features(right->windowdev,&right_features)&&
			!(left_features&WINDOW_FEATURE_TOUCH_INPUT)&&
			(right_features&WINDOW_FEATURE_TOUCH_INPUT)&&
			(left_features&WINDOW_FEATURE_STYLUS_INPUT)&&
			!(right_features&WINDOW_FEATURE_STYLUS_INPUT),
			"rebinding touch moves its output capability");
	}
	if(inputs.touch_registered)(void)input_unregister_device(&inputs.touch);
	if(inputs.stylus_registered)(void)input_unregister_device(&inputs.stylus);
	window_cap_output_destroy(left);
	window_cap_output_destroy(right);
	free(left);free(right);
}

/* A docked keyboard is a fact of the device's own panel, gone when it comes off. */
static void test_keyboard_dock_capability(void){
	window_cap_output*output=zalloc(sizeof(*output));
	static input_dev dock;
	uint32_t features=0;
	bool registered=false;
	int r;
	if(!output){
		check(false,"allocate the keyboard dock fixture");
		return;
	}
	r=window_cap_output_init(output,"window-cap-dock","cap:dock");
	dock=(input_dev){
		.name="window-cap-keyboard-dock",.kind=INPUT_DEVICE_KEYBOARD,.keyboard_dock=true,
	};
	if(!r)r=input_set_capability(&dock,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&dock,EV_KEY,KEY_SPACE);
	if(!r)r=input_set_capability(&dock,EV_KEY,KEY_ENTER);
	if(!r){
		r=input_register_device(&dock);
		registered=!r;
	}
	if(!r){
		check_named(window_cap_features(output->windowdev,&features)&&
			(features&WINDOW_FEATURE_KEYBOARD_DOCK),
			"an attached keyboard dock is reported on the device's own panel");
		output->display.sink_type=DISPLAY_SINK_EXTERNAL;
		check_named(window_cap_features(output->windowdev,&features)&&
			!(features&WINDOW_FEATURE_KEYBOARD_DOCK),
			"an external output has no keyboard dock");
		output->display.sink_type=DISPLAY_SINK_UNSPECIFIED;
		input_set_attached(&dock,false);
		check_named(window_cap_features(output->windowdev,&features)&&
			!(features&WINDOW_FEATURE_KEYBOARD_DOCK),
			"a detached keyboard dock is no longer reported");
	}else check(false,"set up the keyboard dock fixture");
	if(registered)(void)input_unregister_device(&dock);
	window_cap_output_destroy(output);
	free(output);
}

/* A machine may have a keyboard and a mouse of its own: what these add shows against what was there. */
static void test_keyboard_pointer_capability(void){
	window_cap_output*output=zalloc(sizeof(*output));
	static input_dev keyboard,mouse;
	const uint32_t both=WINDOW_FEATURE_KEYBOARD_INPUT|WINDOW_FEATURE_POINTER_INPUT;
	uint32_t before=0,features=0;
	bool keyboard_registered=false,mouse_registered=false;
	int r;
	if(!output){
		check(false,"allocate the keyboard and mouse fixture");
		return;
	}
	r=window_cap_output_init(output,"window-cap-desk","cap:desk");
	keyboard=(input_dev){.name="window-cap-keyboard",.kind=INPUT_DEVICE_KEYBOARD};
	mouse=(input_dev){.name="window-cap-mouse",.kind=INPUT_DEVICE_MOUSE};
	if(!r)r=input_set_capability(&keyboard,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&keyboard,EV_KEY,KEY_SPACE);
	if(!r)r=input_set_capability(&keyboard,EV_KEY,KEY_ENTER);
	if(!r)r=input_set_capability(&mouse,EV_KEY,BTN_LEFT);
	if(!r)r=input_set_capability(&mouse,EV_REL,REL_X);
	if(!r&&!window_cap_features(output->windowdev,&before))r=EIO;
	if(!r){
		r=input_register_device(&keyboard);
		keyboard_registered=!r;
	}
	if(!r){
		check_named(window_cap_features(output->windowdev,&features)&&
			(features&both)==((before&both)|WINDOW_FEATURE_KEYBOARD_INPUT),
			"an attached keyboard is reported, and is no pointer");
		r=input_register_device(&mouse);
		mouse_registered=!r;
	}
	if(!r){
		check_named(window_cap_features(output->windowdev,&features)&&(features&both)==both&&
			(features&WINDOW_FEATURE_KEYBOARD_DOCK)==(before&WINDOW_FEATURE_KEYBOARD_DOCK),
			"an attached keyboard and mouse are reported, and are no dock");
		output->display.sink_type=DISPLAY_SINK_EXTERNAL;
		check_named(window_cap_features(output->windowdev,&features)&&!(features&both),
			"an external output reports neither a keyboard nor a mouse");
		output->display.sink_type=DISPLAY_SINK_UNSPECIFIED;
		input_set_attached(&keyboard,false);
		input_set_attached(&mouse,false);
		check_named(window_cap_features(output->windowdev,&features)&&
			(features&both)==(before&both),
			"an unplugged keyboard and mouse are no longer reported");
	}else check(false,"set up the keyboard and mouse fixture");
	if(mouse_registered)(void)input_unregister_device(&mouse);
	if(keyboard_registered)(void)input_unregister_device(&keyboard);
	window_cap_output_destroy(output);
	free(output);
}

static void test_invalid_display_caps(void){
	device invalid={0};
	window_device windowdev={.display=&invalid};
	window_request request={.device=&windowdev};
	check_named(window_method_caps(&request)==ENODEV,
		"Caps rejects a device that is not a registered display");
}

static void clear_failed_claim(window_client*client){
	window_device*wd=client->device;
	uintn_t flags=spinlock_lock_irqsave(&wd->clients_lock);
	if(wd->manager==client)wd->manager=NULL;
	client->manager=false;
	spinlock_unlock_irqrestore(&wd->clients_lock,flags);
	display_scanout_release(wd->display,client);
}

static void caps_memory_regression(window_lifecycle_fixture*f){
	window_request request={.device=&f->windowdev};
	size_t before,after;
	const char*property;
	bool stable=true;
	int display;
	if(fdt_create_empty_tree(f->of_storage,sizeof(f->of_storage))||
		(display=fdt_add_subnode(f->of_storage,0,"display"))<0||
		fdt_setprop_string(f->of_storage,display,"form-factor","handheld")){
		check(false,"prepare a form-factor Caps fixture");
		return;
	}
	f->of_tree=f->of_storage;
	f->dev.of=(of_node){.fdt=&f->of_tree,.node=display};
	f->windowdev.index=0;
	property=of_property_string(&f->dev.of,"form-factor",0,NULL);
	for(unsigned i=0;i<2048;i++)
		stable=stable&&of_property_string(&f->dev.of,"form-factor",0,NULL)==property;
	check(stable,"repeated Caps property reads borrow one DT string");
	for(unsigned i=0;i<32;i++){
		request.replying=false;
		check(window_method_caps(&request)==0,"Caps accepts a form-factor output");
		if(request.replying)ipcbus_writer_fini(&request.reply);
	}
	before=mm_page_free_count();
	for(unsigned i=0;i<2048;i++){
		request.replying=false;
		if(window_method_caps(&request)!=0){
			check(false,"repeated Caps calls remain successful");
			break;
		}
		if(request.replying)ipcbus_writer_fini(&request.reply);
	}
	after=mm_page_free_count();
	check(after>=before,"repeated Caps calls do not grow kernel memory");
}

typedef struct claim_race{
	window_client*client;
	completion start;
	int result;
}claim_race;

static int claim_client(void*arg){
	claim_race*race=arg;
	(void)wait_for_completion_uninterruptible(&race->start);
	race->result=call(race->client,window_method_manager_claim,0);
	window_client_put(race->client);
	return 0;
}

typedef struct event_race{
	window_client*client;
	completion start;
	completion armed;
	unsigned mode;
}event_race;

enum event_race_mode{
	EVENT_RACE_FRAME,
	EVENT_RACE_RESET,
	EVENT_RACE_DROP,
};

static int queue_events(void*arg){
	event_race*race=arg;
	struct window_event reset={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL,
		.gesture={.kind=WINDOW_SEAT_GESTURE_RESET},
	};
	struct window_event input={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_type=EV_KEY,.input_code=BTN_LEFT,.input_value=1},
	};
	(void)wait_for_completion_uninterruptible(&race->start);
	for(unsigned i=0;i<4096;i++){
		switch(race->mode){
		case EVENT_RACE_RESET:
			window_client_queue_event_data(race->client,&reset);
			break;
		case EVENT_RACE_DROP:
			(void)window_client_queue_input_event(race->client,&input);
			window_client_drop_input_events(race->client);
			break;
		default:
			window_client_queue_event(race->client,WINDOW_EVENT_FRAME,0,i,0);
			break;
		}
		if(i==0)complete(&race->armed);
		task_yield();
	}
	window_client_put(race->client);
	return 0;
}

static window_lifecycle_fixture*schedule_fixture;
static unsigned schedule_mode;

static void schedule_lock_check(window_client*client){
	if(!schedule_fixture||!client)return;
	bool unlocked=spinlock_trylock(&client->event_lock)==0;
	if(!unlocked)switch(schedule_mode){
		case EVENT_RACE_RESET:schedule_fixture->schedule_reset_locked=true;break;
		case EVENT_RACE_DROP:schedule_fixture->schedule_drop_locked=true;break;
		default:schedule_fixture->schedule_frame_locked=true;break;
	}
	else{
		spinlock_unlock(&client->event_lock);
		switch(schedule_mode){
		case EVENT_RACE_RESET:schedule_fixture->schedule_reset_unlocked=true;break;
		case EVENT_RACE_DROP:schedule_fixture->schedule_drop_unlocked=true;break;
		default:schedule_fixture->schedule_frame_unlocked=true;break;
		}
	}
}

static void schedule_hook_clear(void){
	window_client_set_schedule_test_hook(NULL);
	schedule_fixture=NULL;
}

static int concurrent_close(window_lifecycle_fixture*f){
	schedule_fixture=f;
	f->schedule_frame_locked=false;
	f->schedule_frame_unlocked=false;
	f->schedule_reset_locked=false;
	f->schedule_reset_unlocked=false;
	f->schedule_drop_locked=false;
	f->schedule_drop_unlocked=false;
	window_client_set_schedule_test_hook(schedule_lock_check);
	for(unsigned i=0;i<128;i++){
		window_client*client;
		claim_race race={0};
		event_race events={0};
		events.mode=i%3U;
		schedule_mode=events.mode;
		int r=window_client_create(&f->windowdev,3,1002,1002,0,0,AUX_ROLE_NONE,NULL,&client);
		if(r){schedule_hook_clear();return r;}
		race.client=window_client_find(&f->windowdev,client->id,3);
		window_client*observer=window_client_find(&f->windowdev,client->id,3);
		events.client=window_client_find(&f->windowdev,client->id,3);
		if(!race.client||!observer||!events.client){
			window_client_put(race.client);window_client_put(observer);
			window_client_put(events.client);window_client_close(client);
			schedule_hook_clear();return ENOENT;
		}
		completion_init(&race.start,"claim-close-start");
		completion_init(&events.start,"event-close-start");
		completion_init(&events.armed,"event-close-armed");
		task*claimant=task_create_kernel_ex("window-claim-race",claim_client,&race,TASK_PRIORITY_DEFAULT,false);
		task*producer=task_create_kernel_ex("window-event-race",queue_events,&events,TASK_PRIORITY_DEFAULT,false);
		if(!claimant||!producer||(r=task_start(claimant))||
			(r=task_start(producer))){
			if(claimant)task_free(claimant);
			if(producer)task_free(producer);
			window_client_put(race.client);window_client_put(observer);
			window_client_put(events.client);window_client_close(client);
			schedule_hook_clear();return r?:ENOMEM;
		}
		complete(&events.start);
		(void)wait_for_completion_uninterruptible(&events.armed);
		task*closer=start_close(client);
		complete(&race.start);
		(void)task_join(claimant,NULL);
		if(!closer){
			(void)task_join(producer,NULL);window_client_put(observer);
			window_client_close(client);schedule_hook_clear();return ENOMEM;
		}
		(void)task_join(producer,NULL);
		window_client_queue_event(client,WINDOW_EVENT_FRAME,0,0,0);
		bool closed=wait_closed(client);
		check(closed&&!work_pending(&client->event_work)&&
			(race.result==0||race.result==EBADF)&&!client->manager&&
			!f->windowdev.manager&&owner_is(f,NULL),"concurrent ManagerClaim and close leave no output owner");
		clear_failed_claim(client);
		window_client_put(observer);
		(void)task_join(closer,NULL);
	}
	schedule_hook_clear();
	check(f->schedule_frame_locked&&!f->schedule_frame_unlocked,
		"FRAME event work is queued while the client event lock is held");
	check(f->schedule_reset_locked&&!f->schedule_reset_unlocked,
		"RESET event work is queued while the client event lock is held during close");
	check(f->schedule_drop_locked&&!f->schedule_drop_unlocked,
		"drop-input event work is queued while the client event lock is held during close");
	return 0;
}

static int window_lifecycle_selftest(void){
	window_lifecycle_fixture*f=zalloc(sizeof(*f));
	window_client*first=NULL,*second=NULL,*closing=NULL;
	task*closer=NULL;
	int r=0;
	passed=failed=0;
	if(!f)return ENOMEM;
	f->dev=(device){.driver=&window_lifecycle_driver.driver,.data=&f->display,.status=DEVICE_STARTED};
	f->modes[0] = (display_mode) {
		.id = 0, .width = 16, .height = 16, .stride = 64,
		.buffer_length = sizeof(f->pixels), .format = FORMAT_RGBA8888,
	};
	f->modes[1] = (display_mode) {
		.id = 1, .width = 8, .height = 8, .stride = 32,
		.buffer_length = 256, .format = FORMAT_RGBA8888,
	};
	r = display_device_init_private(&f->display, &f->dev, f->pixels,
		sizeof(f->pixels), f->modes, 2, 0);
	if (r)
		goto out;
	window_lifecycle_commit_fixture=f;
	if((r=display_client_register(&window_lifecycle_display_client)))goto out;
	f->windowdev.display=&f->dev;
	f->windowdev.registered=true;
	if((r=ipcbus_kchannel_create("/test/window-lifecycle-selftest","Events",
		&f->events)))goto out;
	f->windowdev.events=f->events;
	spinlock_init(&f->windowdev.clients_lock);
	mutex_init(&f->windowdev.lock,"window-lifecycle");
	mutex_init(&f->windowdev.endpoint_lifetime_lock,"window-lifecycle-endpoint");
	mutex_init(&f->windowdev.eink_lock,"window-lifecycle-eink");
	window_device_clipboard_init(&f->windowdev);
	caps_memory_regression(f);
	f->windowdev.eink_capable=true;
	f->windowdev.eink_refresh_hz=1;
	f->windowdev.eink_update_ms=120;
	check_eink_capability_snapshot(f);
	check_tv_capability_snapshot(f);
	test_output_input_capabilities();
	test_keyboard_dock_capability();
	test_keyboard_pointer_capability();
	test_laptop_form_factor();
	test_invalid_display_caps();
	f->windowdev.eink_capable=false;
	if((r=window_compositor_create(&f->dev,&f->windowdev.compositor)))goto out;
	#ifdef CONFIG_FULL_SELFTEST
	test_ui_probe_create_failure(f);
	test_close_with_ui_probe(f);
	test_activity_finish_failure(f);
	test_frame_request_interleave(f);
	test_frame_request_before_clock_change(f);
	#endif
	static display_record identity;
	memzero(&identity, sizeof(identity));
	(void)display_endpoint_record_get(f->display.endpoint, &identity);
	f->windowdev.endpoint_id = identity.id;
	f->windowdev.attachment_id = identity.attachment;
	check(window_device_identity_valid(&f->windowdev),
		"a newly attached output has a live attachment identity");
	check(!display_endpoint_mode_set(f->display.endpoint, 1) &&
		window_device_identity_valid(&f->windowdev),
		"a successful mode switch advances frame generation without revoking the route");
	if((r=display_endpoint_mode_set(f->display.endpoint, 0)))goto out;
	test_first_present_gate(f);
	test_first_frame_notice(f);
	test_partial_present_content_failure(f);
	test_hidden_partial_present_token(f);
	test_owner_full_admin_stamp(f);
	pause_events(f,true);
	test_close_request(f);
	pause_events(f,false);
	r=window_client_create(&f->windowdev,1,1000,1000,0,0,AUX_ROLE_NONE,NULL,&first);
	if(r)goto out;
	if(!window_client_find(&f->windowdev,first->id,1)){
		window_client_close(first);first=NULL;r=ENOENT;goto out;
	}
	r=window_client_create(&f->windowdev,2,1001,1001,0,0,AUX_ROLE_NONE,NULL,&second);
	if(r)goto out;
	if(!window_client_find(&f->windowdev,second->id,2)){
		window_client_close(second);second=NULL;r=ENOENT;goto out;
	}
	check(first->navigation_epoch&&first->gesture_exclusion_epoch&&
		second->navigation_epoch&&second->gesture_exclusion_epoch&&
		first->navigation_epoch!=second->navigation_epoch&&
		first->gesture_exclusion_epoch!=second->gesture_exclusion_epoch,
		"recreated window owners receive distinct nonzero navigation epochs");
	r=call(first,window_method_manager_claim,0);
	check(!r&&first->manager&&f->windowdev.manager==first&&owner_is(f,first),"first ManagerClaim owns manager and scanout");
	if((r=call(second,window_method_create,1)))goto out;
	manager_window_busy_snapshot_test(first,second);
	if((r=call(second,window_method_destroy,0)))goto out;
	r=call(second,window_method_manager_claim,0);
	bool exclusive=r==EBUSY&&!second->manager&&f->windowdev.manager==first&&owner_is(f,first);
	check(exclusive,"second ManagerClaim is EBUSY without disturbing the first owner");
	/* Recover a failed implementation so the remaining regressions still run. */
	if(!exclusive){
		clear_failed_claim(second);
		uintn_t flags=spinlock_lock_irqsave(&f->windowdev.clients_lock);
		f->windowdev.manager=first;first->manager=true;
		spinlock_unlock_irqrestore(&f->windowdev.clients_lock,flags);
		(void)display_scanout_claim(&f->dev,first,"compositor");
	}
	r=call(first,window_method_manager_release,0);
	check(!r&&!first->manager&&!f->windowdev.manager&&owner_is(f,NULL),"ManagerRelease clears both owners");
	r=call(second,window_method_manager_claim,0);
	check(!r&&second->manager&&owner_is(f,second),"release permits the second client to claim");
	(void)call(second,window_method_manager_release,0);
	pause_events(f,true);
	test_output_lock(f,first,second);
	test_lock_input(f,first,second);
	pause_events(f,false);
	test_focus_follows_activity(f);
	closer=start_close(first);
	if(!closer){r=ENOMEM;goto out;}
	closing=first;
	check(wait_closed(first),"close reaches its reference drain while a request is held");
	r=call(first,window_method_manager_claim,0);
	check(r==EBADF&&!first->manager&&!f->windowdev.manager&&owner_is(f,NULL),"an in-flight ManagerClaim racing close leaves neither owner dangling");
	clear_failed_claim(first);
	window_client_put(first);first=NULL;
	if((r=task_join(closer,NULL)))goto out;
	closer=NULL;closing=NULL;
	r=call(second,window_method_manager_claim,0);
	check(!r&&owner_is(f,second),"a surviving client claims after the racing close");
	(void)call(second,window_method_manager_release,0);
	if((r=concurrent_close(f)))goto out;
	if((r=call(second,window_method_create,7)))goto out;
	check(second->capabilities==WINDOW_WINDOW_CAPABILITY_RESIZE&&
		!(second->capabilities&WINDOW_WINDOW_CAPABILITY_FLOAT),
		"a client declaration with no FLOAT capability is reported without FLOAT");
	if((r=call(second,window_method_manager_claim,0)))goto out;
	test_manager_window_reply_shape(second);
	(void)call(second,window_method_manager_release,0);
	{
		uint64_t navigation_revision=second->navigation_revision;
		uint64_t exclusion_revision=second->gesture_exclusion_revision;
		uint32_t exclusion_count=second->gesture_exclusion_count;
		check(call_as_nonowner(second,window_method_set_navigation,2000)==EPERM&&
			second->navigation_revision==navigation_revision&&
			!second->navigation_immersive&&!second->navigation_back_handler,
			"a non-owner SetNavigation is rejected without state changes");
		check(call_as_nonowner(second,window_method_set_gesture_exclusion,2000)==EPERM&&
			second->gesture_exclusion_revision==exclusion_revision&&
			second->gesture_exclusion_count==exclusion_count,
			"a non-owner SetGestureExclusion is rejected without state changes");
		check(call_as_nonowner(second,window_method_complete_back,2000)==EPERM&&
			second->navigation_revision==navigation_revision&&!second->back_pending,
			"a non-owner CompleteBack is rejected without side effects");
	}
	f->flushed=(area){{0,0},{0,0}};
	f->windowdev.eink_capable=true;
	r=call(second,window_method_present,4);
	check_named(!r&&f->flushed.s.x==0&&f->flushed.s.y==0&&
		f->flushed.d.x==16&&f->flushed.d.y==16,
		"a full Present commits the complete output scene");
	window_eink_cancel_client(&f->windowdev,second);
	check_named(!f->windowdev.eink_pending,
		"the lifecycle fixture cancels its synthetic E-ink Present");
	f->windowdev.eink_capable=false;
	if((r=call(second,window_method_accessibility_set,2)))goto out;
	struct window_accessibility_node*nodes=second->accessibility_nodes;
	char*text=second->accessibility_text;
	closer=start_close(second);
	if(!closer){r=ENOMEM;goto out;}
	closing=second;
	check(wait_closed(second),"close waits while an accessibility request holds its reference");
	bool alive=second->accessibility_nodes==nodes&&nodes&&second->accessibility_text==text&&text;
	check(alive&&second->accessibility_node_count==1&&nodes->id==1&&!memcmp(text,"press",5),"the in-flight request can use its accessibility tree until its reference is released");
	window_client_put(second);second=NULL;
	if((r=task_join(closer,NULL)))goto out;
	closer=NULL;closing=NULL;
	check(!f->windowdev.clients&&!f->windowdev.manager&&!f->windowdev.client_count&&owner_is(f,NULL),"close drains both clients and all output ownership");
	{
		window_client *revoked=NULL,*racer_ref=NULL,*watcher=NULL;
		task *revoker=NULL,*racer=NULL;

		r=window_client_create(&f->windowdev,4,1003,1003,0,0,AUX_ROLE_NONE,NULL,&revoked);
		if(!r)racer_ref=window_client_find(&f->windowdev,revoked->id,4);
		if(!r)watcher=window_client_find(&f->windowdev,revoked->id,4);
		if(!r&&(!racer_ref||!watcher))
			r=ENOENT;
		if(!r){
			revoker=task_create_kernel_ex("window-revoke-race",revoke_output,&f->windowdev,
				TASK_PRIORITY_DEFAULT,false);
			if(!revoker)r=ENOMEM;
			else if(task_start(revoker)){
				task_free(revoker);
				revoker=NULL;
				r=ENOMEM;
			}
		}
		if(!r){
			racer=task_create_kernel_ex("window-close-owned-race",close_owned_client,
				racer_ref,TASK_PRIORITY_DEFAULT,false);
			if(!racer||task_start(racer)){
				if(racer)task_free(racer);
				racer=NULL;
				window_client_put(racer_ref);
				racer_ref=NULL;
				r=ENOMEM;
			}
		}
		if(!r){
			check(wait_closed(revoked),"revoke closes a live client before releasing its output");
			check(racer!=NULL,"a concurrent Close can race an irreversible revoke");
			window_client_put(watcher);
			watcher=NULL;
			if(racer)r=task_join(racer,NULL);
			if(!r&&revoker)r=task_join(revoker,NULL);
			check(!r&&!f->windowdev.clients&&!f->windowdev.client_count,
				"revoke and concurrent Close drain the client without a stale grant");
		}else{
			if(watcher)window_client_put(watcher);
			if(racer_ref)window_client_put(racer_ref);
			if(revoker)(void)task_join(revoker,NULL);
		}
		if(racer&&r) (void)task_join(racer,NULL);
		if(revoker&&r) (void)task_join(revoker,NULL);
		if(revoked&&(!revoker&&!racer))window_client_close(revoked);
	}
out:
	if(window_lifecycle_display_client.registered)
		display_client_unregister(&window_lifecycle_display_client);
	window_lifecycle_commit_fixture=NULL;
	if(first){clear_failed_claim(first);window_client_put(first);if(first!=closing)window_client_close(first);}
	if(second){clear_failed_claim(second);window_client_put(second);if(second!=closing)window_client_close(second);}
	if(closer)(void)task_join(closer,NULL);
	if(f->windowdev.compositor){
		(void)window_compositor_commit(f->windowdev.compositor);
		(void)window_compositor_destroy(f->windowdev.compositor);
	}
	if(f->display.registered)(void)display_device_unregister(&f->display);
	if(f->events)ipcbus_kchannel_destroy(f->events);
	free(f);
	log_info("Window lifecycle self test done: %u passed, %u failed",passed,failed);
	return r?r:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(window_lifecycle,"window-lifecycle",
	"Window owner replacement lifetime",window_lifecycle_selftest,SELFTEST_DEFAULT);
