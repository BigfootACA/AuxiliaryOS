/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include"../../../video/window/device-private.h"
#include"../../../video/window/seat-private.h"
#include"../../../video/window/window-private.h"
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

typedef struct window_secure_input_fixture{
	display_device display;
	display_mode mode;
	device dev;
	window_device windowdev;
	uint8_t pixels[16*16*4];
	window_desktop*desktop;
	window*win;
	window_client*client;
	input_dev*input;
	unsigned index;
	bool display_registered;
	bool index_reserved;
	bool compositor_created;
	bool seat_created;
	bool output_added;
	bool client_created;
	bool input_registered;
}window_secure_input_fixture;

static int window_secure_input_flush(device*dev,const area*dirty){
	(void)dev;(void)dirty;
	return 0;
}

static const display_ops window_secure_input_ops={.flush=window_secure_input_flush};
static display_driver window_secure_input_driver={
	.driver={
		.id="window-secure-input-selftest",
		.name="Window secure input self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_secure_input_ops,
};

static input_event_data window_secure_input_event(unsigned code,int value,
	uint64_t sequence,bool synthetic){
	return (input_event_data){
		.timestamp_ms=timer_read_milliseconds(),
		.sequence=sequence,
		.type=EV_KEY,
		.code=(uint16_t)code,
		.value=value,
		.synthetic=synthetic,
	};
}

static bool window_secure_input_delivered(window_client*client){
	bool ready;
	uintn_t flags;

	flags = spinlock_lock_irqsave(&client->event_lock);
	ready = client->event_count != 0;
	spinlock_unlock_irqrestore(&client->event_lock, flags);
	return ready;
}

static int window_secure_input_manager_inject_key(window_secure_input_fixture*f){
	ipcbus_kcall call={.who={.bus=f->client->bus}};
	window_request request={
		.call=&call,
		.device=&f->windowdev,
		.client=f->client,
	};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"action");
	ipcbus_write_string(&args,"injectKey");
	ipcbus_write_key(&args,"id");
	ipcbus_write_int(&args,f->win->id);
	ipcbus_write_key(&args,"focusSerial");
	ipcbus_write_int(&args,(int64_t)f->windowdev.seat->focus_generation);
	ipcbus_write_key(&args,"code");
	ipcbus_write_int(&args,KEY_A);
	ipcbus_write_key(&args,"pressed");
	ipcbus_write_bool(&args,true);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_manager_action(&request);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static int window_secure_input_set_keys(window_secure_input_fixture*f,pid_t caller,bool focusable,bool take){
	ipcbus_kcall call={.who={.bus=f->client->bus,.pid=caller,.tgid=caller}};
	window_request request={
		.call=&call,
		.device=&f->windowdev,
		.client=f->client,
	};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"focusable");
	ipcbus_write_bool(&args,focusable);
	if(take){
		ipcbus_write_key(&args,"take");
		ipcbus_write_bool(&args,true);
	}
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){
		request.args=ipcbus_view_root(data,length,NULL);
		r=window_method_set_keyboard_focusable(&request);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static int window_secure_input_set_focusable(window_secure_input_fixture*f,pid_t caller,bool focusable){
	return window_secure_input_set_keys(f,caller,focusable,false);
}

/* A lock screen no manager gives the focus takes it from the application below, and gives it back. */
static void window_secure_input_take_focus(window_secure_input_fixture*f,pid_t owner){
	window_seat*seat=f->windowdev.seat;
	window_config config={
		.id=WINDOW_ID_AUTO,.width=16,.height=16,.format=FORMAT_RGBA8888,.opacity=255,.visible=true,
	};
	window*app=NULL;
	int r=window_create_on_desktop(f->desktop,&config,&app);
	if(!r)r=window_compositor_commit(f->windowdev.compositor);
	if(!r)r=window_seat_set_keyboard_focus(seat,app);
	check(!r&&seat->keyboard_focus_id==app->id,"an application has the focus");
	if(!r){
		check(window_secure_input_set_keys(f,owner+1,true,true)==EPERM&&
			window_secure_input_set_keys(f,owner,false,true)==EINVAL&&seat->keyboard_focus_id==app->id,
			"only the shell window's owner takes the focus, and not while it takes no keys");
		check(!window_secure_input_set_keys(f,owner,true,true)&&seat->keyboard_focus_id==f->win->id,
			"the shell window's owner takes the focus from the application");
		check(!window_secure_input_set_keys(f,owner,false,false)&&
			!window_secure_input_set_keys(f,owner,true,false)&&seat->keyboard_focus_id==app->id,
			"and gives it back");
		(void)window_seat_set_keyboard_focus(seat,f->win);
	}
	if(app)(void)window_destroy(app);
}

static void window_secure_input_focusable(window_secure_input_fixture*f){
	task*self=task_current();
	pid_t owner=f->client->owner_pid;
	uint32_t role=f->client->role;
	check(window_secure_input_set_focusable(f,owner,false)==EPERM&&!f->win->keyboard_focus_ignore,
		"only a shell-role window may change whether it takes keys");
	f->client->role=WINDOW_ROLE_SHELL;
	check(window_secure_input_set_focusable(f,owner+1,false)==EPERM&&!f->win->keyboard_focus_ignore,
		"another process cannot change whether a shell window takes keys");
	/* The role is rechecked against a live service lease of the caller. */
	uint8_t saved_role=self->aux_role;
	uint64_t saved_instance=self->aux_role_instance,saved_image=self->aux_role_image;
	char saved_unit[sizeof(self->aux_role_unit)];
	memcpy(saved_unit,self->aux_role_unit,sizeof(saved_unit));
	f->client->owner_pid=self->tgid;
	self->aux_role=AUX_ROLE_NONE;
	check(window_secure_input_set_focusable(f,self->tgid,false)==EPERM&&!f->win->keyboard_focus_ignore,
		"a shell window's owner without its service lease cannot change whether it takes keys");
	self->aux_role=AUX_ROLE_SERVICE;
	self->aux_role_instance=self->aux_role_image=1;
	strlcpy(self->aux_role_unit,"desktop-session",sizeof(self->aux_role_unit));
	check(!window_secure_input_set_focusable(f,self->tgid,false)&&f->win->keyboard_focus_ignore&&
		!window_secure_input_set_focusable(f,self->tgid,true)&&!f->win->keyboard_focus_ignore,
		"the shell window's owner changes whether it takes keys");
	window_secure_input_take_focus(f,self->tgid);
	self->aux_role=saved_role;
	self->aux_role_instance=saved_instance,self->aux_role_image=saved_image;
	memcpy(self->aux_role_unit,saved_unit,sizeof(saved_unit));
	f->client->owner_pid=owner;
	f->client->role=role;
}

/* text for ClipboardSet; foreground_only is what the dispatcher sets for an app. */
static int window_secure_input_clipboard_call(
	window_secure_input_fixture*f,window_method_fn method,bool text,bool foreground_only
){
	ipcbus_kcall call={.who={.bus=f->client->bus}};
	window_request request={
		.call=&call,
		.device=&f->windowdev,
		.client=f->client,
		.foreground_only=foreground_only,
	};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(text){
		ipcbus_write_key(&args,"text");
		ipcbus_write_blob(&args,"x",1);
	}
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

/* Whether an app's Set, Query and Read all answer result. */
static bool window_secure_input_clipboard_answers(window_secure_input_fixture*f,int result){
	return window_secure_input_clipboard_call(f,window_method_clipboard_set,true,true)==result&&
		window_secure_input_clipboard_call(f,window_method_clipboard_query,false,true)==result&&
		window_secure_input_clipboard_call(f,window_method_clipboard_read,false,true)==result;
}

static window_seat*window_secure_input_barrier_seat;

/* Runs between the text of a Set being taken and it being put on the clipboard. */
static void window_secure_input_unfocus(void*source,size_t length){
	(void)source;(void)length;
	(void)window_seat_set_keyboard_focus(window_secure_input_barrier_seat,NULL);
}

static void window_secure_input_clipboard(window_secure_input_fixture*f){
	window_clipboard_state before,after;
	window_config config={
		.id=WINDOW_ID_AUTO,
		.width=16,
		.height=16,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	window*cover=NULL;
	check(window_secure_input_clipboard_answers(f,0),
		"an app whose window holds the keyboard reaches the clipboard");
	check(!window_seat_set_keyboard_focus(f->windowdev.seat,NULL)&&
		!window_device_clipboard_query(&f->windowdev,&before)&&
		window_secure_input_clipboard_answers(f,EACCES)&&
		!window_device_clipboard_query(&f->windowdev,&after)&&after.generation==before.generation,
		"an app that lost the keyboard is refused and changes nothing");
	check(!window_secure_input_clipboard_call(f,window_method_clipboard_query,false,false),
		"the session's own parts reach the clipboard without the keyboard");
	check(!window_seat_set_keyboard_focus(f->windowdev.seat,f->win)&&
		window_secure_input_clipboard_answers(f,0),
		"an app reaches the clipboard again once it has the keyboard back");
	window_secure_input_barrier_seat=f->windowdev.seat;
	window_clipboard_store_test_set_barrier(window_secure_input_unfocus);
	check(!window_device_clipboard_query(&f->windowdev,&before)&&
		window_secure_input_clipboard_call(f,window_method_clipboard_set,true,true)==EACCES&&
		!window_device_clipboard_query(&f->windowdev,&after)&&after.generation==before.generation,
		"a Set whose app loses the keyboard before the commit changes nothing");
	window_clipboard_store_test_set_barrier(NULL);
	check(!window_seat_set_keyboard_focus(f->windowdev.seat,f->win),
		"the clipboard fixture gets the keyboard back");
	f->client->activity=WINDOW_ACTIVITY_PAUSED;
	check(window_secure_input_clipboard_answers(f,EACCES),
		"a paused app is refused");
	f->client->activity=0;
	f->client->has_window=false;
	check(window_secure_input_clipboard_answers(f,EACCES),
		"a client with no window is refused");
	f->client->has_window=true;
	/* A modal window, as a lock screen is, takes every other window out of reach. */
	check(!window_create_on_desktop(f->desktop,&config,&cover)&&
		!window_set_modal(cover,true)&&window_secure_input_clipboard_answers(f,EACCES),
		"an app behind a modal window is refused");
	if(cover){
		(void)window_set_modal(cover,false);
		(void)window_destroy(cover);
	}
	check(!window_set_visible(f->win,false)&&window_secure_input_clipboard_answers(f,EACCES),
		"a hidden app is refused");
	check(!window_set_visible(f->win,true)&&
		!window_seat_set_keyboard_focus(f->windowdev.seat,f->win),
		"the clipboard fixture restores its window");
}

/* Events the window gets when the seat reports one of type, injected or not. */
static unsigned window_secure_input_report(
	window_secure_input_fixture*f,window_seat_event_type type,unsigned code,bool synthetic
){
	window_seat_event source={
		.serial=1,
		.type=type,
		.input=window_secure_input_event(code,1,200,synthetic),
		.has_target=true,
	};
	uintn_t flags;
	unsigned count;
	source.target.config.id=f->win->id;
	if(type==WINDOW_SEAT_EVENT_GAMEPAD&&code==SYN_DROPPED)source.input.type=EV_SYN,source.input.value=0;
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	f->client->event_tail=f->client->event_count=0;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	window_device_seat_event(f->windowdev.seat,&source,&f->windowdev);
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	count=f->client->event_count;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	return count;
}

static void window_secure_input_types(window_secure_input_fixture*f){
	static const struct{window_seat_event_type type;unsigned code;}acts[]={
		{WINDOW_SEAT_EVENT_KEYBOARD_KEY,KEY_ENTER},
		{WINDOW_SEAT_EVENT_POINTER_BUTTON,BTN_LEFT},
		{WINDOW_SEAT_EVENT_TOUCH_DOWN,BTN_TOUCH},
		{WINDOW_SEAT_EVENT_TOUCH_UP,BTN_TOUCH},
		{WINDOW_SEAT_EVENT_STYLUS_DOWN,BTN_TOUCH},
		{WINDOW_SEAT_EVENT_GAMEPAD,BTN_SOUTH},
	};
	bool refused=true,taken=true;
	for(size_t index=0;index<ARRAY_SIZE(acts);index++){
		if(window_secure_input_report(f,acts[index].type,acts[index].code,true))refused=false;
		if(window_secure_input_report(f,acts[index].type,acts[index].code,false)!=1)taken=false;
	}
	check(refused,"a secure window gets no injected key, click, touch, pen or gamepad press");
	check(taken,"a secure window gets the same presses from a real device");
	check(window_secure_input_report(f,WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT,0,true)==1&&
		window_secure_input_report(f,WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN,0,true)==1&&
		window_secure_input_report(f,WINDOW_SEAT_EVENT_TOUCH_CANCEL,0,true)==1&&
		window_secure_input_report(f,WINDOW_SEAT_EVENT_GAMEPAD,SYN_DROPPED,true)==1,
		"a secure window hears of focus moves and cancels that injected input caused");
}

static void window_secure_input_close(window_secure_input_fixture*f){
	if(!f)return;
	if(f->input_registered){
		(void)input_unregister_device(f->input);
		f->input_registered=false;
	}
	if(f->seat_created&&f->windowdev.seat)
		(void)window_seat_set_keyboard_focus(f->windowdev.seat,NULL);
	if(f->client_created&&f->client){
		window_client_close_held(f->client);
		f->client_created=false;
		f->client=NULL;
		f->win=NULL;
	}
	if(f->output_added){
		window_input_remove_output(&f->windowdev);
		f->output_added=false;
	}
	if(f->desktop){
		window_desktop_put(f->desktop);
		f->desktop=NULL;
	}
	if(f->seat_created&&f->windowdev.seat){
		(void)window_seat_shutdown(f->windowdev.seat);
		(void)window_seat_destroy(f->windowdev.seat);
		f->windowdev.seat=NULL;
		f->seat_created=false;
	}
	if(f->compositor_created&&f->windowdev.compositor){
		(void)window_compositor_commit(f->windowdev.compositor);
		(void)window_compositor_destroy(f->windowdev.compositor);
		f->windowdev.compositor=NULL;
		f->compositor_created=false;
	}
	window_device_clipboard_destroy(&f->windowdev);
	if(f->index_reserved){
		window_device_registry_remove(&f->windowdev);
		window_device_registry_release(f->index);
		f->index_reserved=false;
	}
	if(f->display_registered&&f->display.registered){
		(void)display_device_unregister(&f->display);
		f->display_registered=false;
	}
	free(f->input);
	f->input=NULL;
}

void test_window_input_secure_tag(void){
	window_secure_input_fixture*f=zalloc(sizeof(*f));
	input_event_data synthetic,physical;
	struct window_event event;
	uintn_t flags;
	unsigned count;
	uint32_t event_flags;
	uint16_t event_code;
	int32_t event_value;
	int r=0;
	if(unlikely(!f)){
		check(false,"window secure input test allocates its fixture");
		return;
	}
	f->dev=(device){
		.driver=&window_secure_input_driver.driver,
		.data=&f->display,
		.status=DEVICE_STARTED,
	};
	f->mode=(display_mode){
		.width=16,
		.height=16,
		.stride=64,
		.buffer_length=sizeof(f->pixels),
		.format=FORMAT_RGBA8888,
	};
	if((r=display_device_init_private(&f->display,&f->dev,f->pixels,
	   sizeof(f->pixels),&f->mode,1,0))!=0)goto out;
	f->display_registered=true;
	f->windowdev.display=&f->dev;
	{
		display_record identity={0};
		if((r=display_endpoint_record_get(f->display.endpoint,&identity))!=0)
			goto out;
		f->windowdev.endpoint_id=identity.id;
		f->windowdev.attachment_id=identity.attachment;
	}
	mutex_init(&f->windowdev.lock,"window-secure-input");
	spinlock_init(&f->windowdev.clients_lock);
	window_device_clipboard_init(&f->windowdev);
	if((r=window_device_registry_reserve(&f->index))!=0)goto out;
	f->index_reserved=true;
	f->windowdev.index=f->index;
	if((r=window_compositor_create(&f->dev,&f->windowdev.compositor))!=0)goto out;
	f->compositor_created=true;
	if((r=window_seat_create(f->windowdev.compositor,window_device_seat_event,
	   &f->windowdev,&f->windowdev.seat))!=0)goto out;
	f->seat_created=true;
	if((r=window_device_registry_publish(&f->windowdev))!=0)goto out;
	if((r=window_input_add_output(&f->windowdev))!=0)goto out;
	f->output_added=true;
	if((r=window_compositor_active_desktop(f->windowdev.compositor,
	   &f->desktop))!=0)goto out;
	if((r=window_client_create(&f->windowdev,0x5731,9001,9001,0,0,AUX_ROLE_NONE,
		NULL,&f->client))!=0)goto out;
	f->client_created=true;
	window_config config={
		.id=WINDOW_ID_AUTO,
		.width=16,
		.height=16,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
		.secure_input=true,
	};
	if((r=window_create_on_desktop(f->desktop,&config,&f->win))!=0)goto out;
	check(f->win->secure_input,
		"window creation stores secure input before event delivery");
	window_client_bind_surface(f->client,f->win->id);
	f->client->win=f->win;
	f->client->secure_input=f->win->secure_input;
	if((r=window_compositor_commit(f->windowdev.compositor))!=0)goto out;
	if((r=window_seat_set_keyboard_focus(f->windowdev.seat,f->win))!=0)goto out;
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	f->client->event_tail=f->client->event_count=0;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	f->input=zalloc(sizeof(*f->input));
	if(unlikely(!f->input)){
		r=ENOMEM;
		goto out;
	}
	f->input->name="window-secure-input-test";
	f->input->phys="window-secure-input-test/0";
	f->input->kind=INPUT_DEVICE_KEYBOARD;
	if((r=input_set_capability(f->input,EV_KEY,KEY_A))!=0)goto out;
	if((r=input_register_device(f->input))!=0)goto out;
	f->input_registered=true;
	synthetic=window_secure_input_event(KEY_A,1,101,true);
	physical=window_secure_input_event(KEY_A,1,102,false);
	/*
	 * The injection callback runs on one CPU while this matching physical
	 * event is already the device queue's newest entry, as an IRQ or another
	 * CPU could have made it. The handler must use the event it was passed,
	 * not look the newest matching queue entry up again.
	 */
	flags=spinlock_lock_irqsave(&f->input->event_lock);
	f->input->events[0]=physical;
	f->input->event_head=0;
	f->input->event_count=1;
	spinlock_unlock_irqrestore(&f->input->event_lock,flags);
	window_input_event_data(f->input,&synthetic,NULL);
	window_input_event_data(f->input,&physical,NULL);
	selftest_wait_while(!window_secure_input_delivered(f->client))task_yield();
	/* Let an incorrectly forwarded synthetic frame reach the client too. */
	task_msleep(20);
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	count=f->client->event_count;
	event=f->client->events[f->client->event_tail];
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	event_flags=count?event.flags:0;
	event_code=count?event.input.input_code:0;
	event_value=count?event.input.input_value:0;
	check(count==1&&event.type==WINDOW_EVENT_KEYBOARD_KEY&&
		!(event_flags&WINDOW_EVENT_SYNTHETIC)&&event_code==KEY_A&&
		event_value==1,
		"window input keeps the injected event's synthetic tag and delivers only the physical event to a secure window");
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	f->client->event_tail=f->client->event_count=0;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	r=window_seat_inject_key_to_window(f->windowdev.seat,f->win,KEY_A,true);
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	count=f->client->event_count;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	check(!r&&count==0,
		"ManagerAction injectKey is synthetic and is dropped by a secure window");
	f->windowdev.manager=f->client;
	f->client->manager=true;
	r=window_secure_input_manager_inject_key(f);
	flags=spinlock_lock_irqsave(&f->client->event_lock);
	count=f->client->event_count;
	spinlock_unlock_irqrestore(&f->client->event_lock,flags);
	check(!r&&count==0,
		"production ManagerAction injectKey is synthetic and is dropped by a secure window");
	f->client->manager=false;
	f->windowdev.manager=NULL;
	{
		input_event_data manager_input=window_secure_input_event(KEY_A,1,103,false);
		input_id source={.bustype=BUS_VIRTUAL,.vendor=1,.product=1,.version=1};
		flags=spinlock_lock_irqsave(&f->client->event_lock);
		f->client->event_tail=f->client->event_count=0;
		spinlock_unlock_irqrestore(&f->client->event_lock,flags);
		r=window_seat_inject_device_input(
			f->windowdev.seat,f->win,&manager_input,
			WINDOW_INPUT_SOURCE_GAMEPAD, &source, false
		);
		flags=spinlock_lock_irqsave(&f->client->event_lock);
		count=f->client->event_count;
		spinlock_unlock_irqrestore(&f->client->event_lock,flags);
		check(!r&&count==0,
			"ManagerAction injectInput is synthetic and is dropped by a secure window");
	}
	window_secure_input_types(f);
	window_secure_input_clipboard(f);
	/* Last: the window loses the keys and does not get them back. */
	window_secure_input_focusable(f);
out:
	if(r)check(false,"window secure input fixture setup");
	window_secure_input_close(f);
	free(f);
}
