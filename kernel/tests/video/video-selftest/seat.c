/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../drivers/interaction/input/hid/hid.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include"../../../video/window/device-private.h"
#include"../../../video/window/seat-private.h"
#include<sys/window.h>
#include<stdio.h>
#include<stdlib.h>

#define WINDOW_SEAT_TEST_EVENTS 64U

typedef struct window_seat_test_state{
	window_seat_event events[WINDOW_SEAT_TEST_EVENTS];
	size_t count;
	int destroy_result;
	int reenter_result;
	uint64_t input_sequence;
	bool destroy_on_event;
	bool reenter_on_event;
}window_seat_test_state;

static void window_seat_test_event(
	window_seat*seat,const window_seat_event*event,void*data
){
	window_seat_test_state*state=data;
	if(state->count<ARRAY_SIZE(state->events))state->events[state->count++]=*event;
	if(state->destroy_on_event){
		state->destroy_on_event=false;
		state->destroy_result=window_seat_destroy(seat);
	}
	if(state->reenter_on_event){
		state->reenter_on_event=false;
		state->reenter_result=window_seat_set_pointer_position(seat,2,1);
	}
}

static void window_seat_test_reset(window_seat_test_state*state){
	state->count=0;
	memzero(state->events,sizeof(state->events));
}

static int window_seat_test_manager_action(
	window_client *caller, uint32_t id, uint64_t birth
)
{
	ipcbus_kcall kcall = {.who = {.bus = caller->bus}};
	window_request request = {
		.call = &kcall,
		.device = caller->device,
		.client = caller,
	};
	ipcbus_writer args;
	const void *data;
	size_t length;
	int r;
	ipcbus_writer_init(&args, NULL, 0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args, "action");
	ipcbus_write_string(&args, "injectInput");
	ipcbus_write_key(&args, "id");
	ipcbus_write_int(&args, id);
	ipcbus_write_key(&args, "birth");
	ipcbus_write_int(&args, (int64_t)birth);
	ipcbus_write_key(&args, "sourceKind");
	ipcbus_write_int(&args, WINDOW_INPUT_SOURCE_TOUCHSCREEN);
	ipcbus_write_key(&args, "sourceBustype");
	ipcbus_write_int(&args, BUS_VIRTUAL);
	ipcbus_write_key(&args, "sourceVendor");
	ipcbus_write_int(&args, 1);
	ipcbus_write_key(&args, "sourceProduct");
	ipcbus_write_int(&args, 1);
	ipcbus_write_key(&args, "sourceVersion");
	ipcbus_write_int(&args, 1);
	ipcbus_write_key(&args, "inputType");
	ipcbus_write_int(&args, EV_KEY);
	ipcbus_write_key(&args, "inputCode");
	ipcbus_write_int(&args, KEY_A);
	ipcbus_write_key(&args, "inputValue");
	ipcbus_write_int(&args, 1);
	ipcbus_write_key(&args, "timestampMs");
	ipcbus_write_int(&args, 1);
	ipcbus_write_key(&args, "sequence");
	ipcbus_write_int(&args, 1);
	ipcbus_write_map_end(&args);
	r = ipcbus_writer_finish(&args, &data, &length);
	if (!r) {
		request.args = ipcbus_view_root(data, length, NULL);
		r = window_method_manager_action(&request);
	}
	ipcbus_writer_fini(&args);
	return r;
}

static bool window_seat_test_production_fallback(
	window_device *windowdev, window_seat *seat, window *shell, window *app,
	window_seat_test_state *events
)
{
	static window_client manager, shell_client, app_client, ordinary;
	window_client *old_clients = windowdev->clients;
	window_client *old_manager = windowdev->manager;
	int shell_result,app_result,ordinary_result;

	window_client_init(&manager, windowdev);
	window_client_init(&shell_client, windowdev);
	window_client_init(&app_client, windowdev);
	window_client_init(&ordinary, windowdev);
	manager.bus = 701;
	manager.manager = true;
	manager.listed = true;
	shell_client.bus = 702;
	shell_client.id = 2;
	shell_client.birth = 2;
	shell_client.window_id = shell->id;
	shell_client.role = WINDOW_ROLE_SHELL;
	shell_client.has_window = true;
	shell_client.listed = true;
	shell_client.win = shell;
	memcpy(shell_client.title, "Desktop Shell", sizeof("Desktop Shell"));
	app_client.bus = 703;
	app_client.id = 3;
	app_client.birth = 3;
	app_client.window_id = app->id;
	app_client.has_window = true;
	app_client.listed = true;
	app_client.win = app;
	ordinary.bus = 704;
	ordinary.listed = true;
	manager.next = &shell_client;
	shell_client.next = &app_client;
	app_client.next = NULL;
	windowdev->clients = &manager;
	windowdev->manager = &manager;
	windowdev->seat = seat;
	window_seat_test_reset(events);
	shell_result = window_seat_test_manager_action(&manager, shell->id, shell_client.birth);
	bool shell_delivered = shell_result == 0 && events->count == 1 &&
		events->events[0].target.config.id == shell->id;
	window_seat_test_reset(events);
	app_result = window_seat_test_manager_action(&manager, app->id, app_client.birth);
	bool app_denied = app_result == EACCES && !events->count;
	window_seat_test_reset(events);
	ordinary_result = window_seat_test_manager_action(&ordinary, shell->id, shell_client.birth);
	windowdev->clients = old_clients;
	windowdev->manager = old_manager;
	log_info(
		"ManagerAction no-focus results shell=%d app=%d ordinary=%d",
		shell_result,app_result,ordinary_result
	);
	return shell_delivered && app_denied && ordinary_result == EPERM;
}

/*
 * A touch also moves the pointer, which routes pointer events of its own:
 * the touch events alone, in the order they were routed, up to cap.
 */
static size_t window_seat_test_touches(const window_seat_test_state*state,const window_seat_event**out,size_t cap){
	size_t found=0;
	for(size_t index=0;index<state->count&&found<cap;index++){
		unsigned type=state->events[index].type;
		if(type>=WINDOW_SEAT_EVENT_TOUCH_DOWN&&type<=WINDOW_SEAT_EVENT_TOUCH_CANCEL)out[found++]=&state->events[index];
	}
	return found;
}

static int window_seat_test_input(
	window_seat*seat,input_dev*source,window_seat_test_state*state,
	unsigned type,unsigned code,int value
){
	input_event_data event={
		.timestamp_ms=++state->input_sequence,
		.sequence=state->input_sequence,
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
	};
	if(type==EV_ABS&&code<=ABS_MAX){
		event.minimum=source->absinfo[code].minimum;
		event.maximum=source->absinfo[code].maximum;
	}
	return window_seat_route_input(seat,source,&event);
}

static int window_seat_test_hid_report(
	window_seat*seat,hid_device*hid,const uint8_t*report,
	window_seat_test_state*state
){
	input_event_data*events=malloc(INPUT_EVENT_QUEUE_LEN*sizeof(*events));
	size_t count;
	int r=hidinput_report(hid,(uint8_t*)report,1);
	if(!events)return ENOMEM;
	if(r){free(events);return r;}
	count=input_fetch_events(&hid->input,events,INPUT_EVENT_QUEUE_LEN);
	for(size_t index=0;index<count;index++){
		r=window_seat_route_input(seat,&hid->input,&events[index]);
		if(r){free(events);return r;}
	}
	free(events);
	(void)state;
	return 0;
}

static bool window_seat_test_hid_absolute(
	window_seat*seat,window_seat_test_state*state
){
	static const uint8_t descriptor[]={
		0x05,0x01,0x09,0x02,0xa1,0x01,
		0x09,0x37,0x15,0x00,0x25,0x7f,0x75,0x08,0x95,0x01,0x81,0x02,
		0xc0,
	};
	static const uint8_t first[]={127};
	static const uint8_t wrapped[]={0};
	usb_hcd hcd={0};
	usb_bus bus={.hcd=&hcd};
	usb_device udev={.bus=&bus};
	usb_interface interface={.udev=&udev};
	hid_device*hid=calloc(1,sizeof(*hid));
	bool seated=false,ok=false;
	int r;
	if(unlikely(!hid))return false;
	hid->interface=&interface;
	strncpy(hid->name,"window-hid-absolute-dial-test",sizeof(hid->name)-1U);
	strncpy(hid->phys,"selftest/window-hid-dial",sizeof(hid->phys)-1U);
	r=hid_parse_report(hid,descriptor,sizeof(descriptor));
	if(!r)r=hidinput_connect(hid);
	if(!r&&!input_test_capability(&hid->input,EV_ABS,ABS_RUDDER))r=EIO;
	if(!r)r=window_seat_add_input(seat,&hid->input),seated=!r;
	if(!r){
		window_seat_test_reset(state);
		r=window_seat_test_hid_report(seat,hid,first,state);
		if(!r&&state->count)r=EIO;
	}
	if(!r){
		window_seat_test_reset(state);
		r=window_seat_test_hid_report(seat,hid,wrapped,state);
		if(!r&&!(state->count==1&&
			state->events[0].type==WINDOW_SEAT_EVENT_ROTARY&&
			state->events[0].input.type==EV_REL&&
			state->events[0].input.code==REL_DIAL&&
			state->events[0].input.value==1&&
			state->events[0].target.config.id==602))r=EIO;
	}
	ok=!r;
	if(seated)(void)window_seat_remove_input(seat,&hid->input);
	hidinput_disconnect(hid);
	hid_release_reports(hid);
	free(hid);
	return ok;
}

void test_window_seat_routing(void){
	static const window_config shell_config = {
		.id = 606, .width = 12, .height = 8, .format = FORMAT_RGB888,
		.opacity = 255, .visible = true, .role = WINDOW_ROLE_SHELL,
	};

	static uint8_t output[384]={0};
	window_seat_test_state*routed;
	window_compositor*compositor=NULL;
	window_seat*seat=NULL,*duplicate=NULL;
	static window_device production;
	window_desktop*primary=NULL,*alternate=NULL;
	window *bottom = NULL;
	window *top = NULL;
	window *shell = NULL;
	window *no_focus = NULL;
	window *alternate_window = NULL;
	window*ime_window=NULL;
	window*overflow_window=NULL;
	window_seat_state state;
	window_desktop*overflow_desktop=NULL,*default_desktop=NULL;
	input_dev*mouse,*second_mouse,*keyboard,*touch,*stylus_touch,*gamepad,*second_gamepad;
	uint64_t gamepad_instance=0,second_gamepad_instance=0;
	static display_test_state display={
		.modes={{
			.id=0,
			.width=12,
			.height=8,
			.stride=48,
			.buffer_length=sizeof(output),
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&display};
	window_config bottom_config={
		.id=601,
		.width=12,
		.height=8,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	window_config top_config={
		.id=602,
		.x=4,
		.y=1,
		.width=4,
		.height=3,
		.border_width=1,
		.format=FORMAT_RGB888,
		.border_color=color_blue,
		.opacity=255,
		.visible=true,
	};
	window_config alternate_config={
		.id=603,
		.width=12,
		.height=8,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	window_config no_focus_config={
		.id=604,
		.x=9,
		.width=3,
		.height=3,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
		.keyboard_focus_ignore=true,
	};
	window_config ime_config={
		.id=605,
		.width=12,
		.height=8,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
		.input_ignore=true,
		.role=WINDOW_ROLE_IME,
	};
	routed=malloc(sizeof(*routed));
	mouse=malloc(sizeof(*mouse));
	second_mouse=malloc(sizeof(*second_mouse));
	keyboard=malloc(sizeof(*keyboard));
	touch=malloc(sizeof(*touch));
	stylus_touch=malloc(sizeof(*stylus_touch));
	gamepad=malloc(sizeof(*gamepad));
	second_gamepad=malloc(sizeof(*second_gamepad));
	if(unlikely(!routed||!mouse||!second_mouse||!keyboard||!touch||!stylus_touch||
		!gamepad||!second_gamepad)){
		free(routed);
		free(mouse);
		free(second_mouse);
		free(keyboard);
		free(touch);
		free(stylus_touch);
		free(gamepad);
		free(second_gamepad);
		check(false,"window seat test allocates its routed-event and input state");
		return;
	}
	memzero(routed,sizeof(*routed));
	memzero(mouse,sizeof(*mouse));
	memzero(second_mouse,sizeof(*second_mouse));
	memzero(keyboard,sizeof(*keyboard));
	memzero(touch,sizeof(*touch));
	memzero(stylus_touch,sizeof(*stylus_touch));
	memzero(gamepad,sizeof(*gamepad));
	memzero(second_gamepad,sizeof(*second_gamepad));
	mouse->name="seat-test-mouse";
	mouse->kind=INPUT_DEVICE_MOUSE;
	mouse->properties=INPUT_PROP_POINTER;
	second_mouse->name="seat-test-second-mouse";
	second_mouse->kind=INPUT_DEVICE_MOUSE;
	second_mouse->properties=INPUT_PROP_POINTER;
	keyboard->name="seat-test-keyboard";
	keyboard->kind=INPUT_DEVICE_KEYBOARD;
	touch->name="seat-test-touchscreen";
	touch->kind=INPUT_DEVICE_TOUCHSCREEN;
	touch->properties=INPUT_PROP_DIRECT;
	stylus_touch->name="seat-test-touchscreen-pen";
	stylus_touch->kind=INPUT_DEVICE_TOUCHSCREEN;
	stylus_touch->properties=INPUT_PROP_DIRECT;
	gamepad->name="seat-test-gamepad";
	gamepad->kind=INPUT_DEVICE_GAMEPAD;
	second_gamepad->name="seat-test-second-gamepad";
	second_gamepad->kind=INPUT_DEVICE_GAMEPAD;
	check(
		input_set_abs_params(touch,ABS_MT_POSITION_X,0,1079,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_POSITION_Y,0,2247,0,0,0)==0,
		"portrait touch axes retain their event coordinate ranges"
	);
	for(unsigned corner=0;corner<4;corner++){
		int x=corner&1?1079:0,y=corner&2?2247:0;
		check(
			window_seat_map_axis(touch,ABS_MT_POSITION_X,x,1080)==x&&
			window_seat_map_axis(touch,ABS_MT_POSITION_Y,y,2248)==y&&
			window_seat_map_axis(touch,ABS_MT_POSITION_X,x,720)==(corner&1?719:0)&&
			window_seat_map_axis(touch,ABS_MT_POSITION_Y,y,1440)==(corner&2?1439:0),
			"all touch corners reach the matching display edges at native and scaled sizes"
		);
	}
	check(
		input_set_capability(mouse,EV_REL,REL_X)==0&&
		input_set_capability(mouse,EV_REL,REL_Y)==0&&
		input_set_capability(mouse,EV_REL,REL_WHEEL)==0&&
		input_set_capability(mouse,EV_KEY,BTN_LEFT)==0&&
		input_set_capability(second_mouse,EV_REL,REL_X)==0&&
		input_set_capability(second_mouse,EV_REL,REL_Y)==0&&
		input_set_capability(second_mouse,EV_REL,REL_DIAL)==0&&
		input_set_abs_params(second_mouse,ABS_RUDDER,0,127,0,0,0)==0&&
		input_set_capability(second_mouse,EV_KEY,BTN_LEFT)==0&&
		input_set_capability(keyboard,EV_KEY,KEY_A)==0&&
		input_set_capability(gamepad,EV_KEY,BTN_SOUTH)==0&&
		input_set_capability(gamepad,EV_KEY,BTN_TL)==0&&
		input_set_abs_params(gamepad,ABS_X,-32768,32767,0,0,0)==0&&
		input_set_abs_params(gamepad,ABS_Z,0,255,0,0,0)==0&&
		input_set_abs_params(gamepad,ABS_HAT0X,-1,1,0,0,0)==0&&
		input_set_capability(second_gamepad,EV_KEY,BTN_SOUTH)==0&&
		input_set_abs_params(second_gamepad,ABS_X,-32768,32767,0,0,0)==0&&
		input_set_capability(keyboard,EV_REL,REL_DIAL)==0&&
		input_set_capability(touch,EV_KEY,BTN_TOUCH)==0&&
		input_set_abs_params(touch,ABS_MT_SLOT,0,1,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_TRACKING_ID,-1,65535,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_POSITION_X,0,11,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_POSITION_Y,0,7,0,0,0)==0,
		"window seat test inputs expose Linux pointer, keyboard, and multitouch capabilities"
	);
	check(
		input_set_capability(stylus_touch,EV_KEY,BTN_TOUCH)==0&&
		input_set_capability(stylus_touch,EV_KEY,BTN_TOOL_PEN)==0&&
		input_set_abs_params(stylus_touch,ABS_X,0,11,0,0,0)==0&&
		input_set_abs_params(stylus_touch,ABS_Y,0,7,0,0,0)==0&&
		input_set_abs_params(stylus_touch,ABS_MT_SLOT,0,1,0,0,0)==0&&
		input_set_abs_params(stylus_touch,ABS_MT_TRACKING_ID,-1,65535,0,0,0)==0&&
		input_set_abs_params(stylus_touch,ABS_MT_POSITION_X,0,11,0,0,0)==0&&
		input_set_abs_params(stylus_touch,ABS_MT_POSITION_Y,0,7,0,0,0)==0,
		"a direct touchscreen with a pen tool advertises both input paths"
	);
	check(
		display_device_init(
			&display.display,&dev,output,sizeof(output),display.modes,1,0
		)==0&&window_compositor_create(&dev,&compositor)==0&&
		window_create(compositor,&bottom_config,&bottom)==0&&
		window_create(compositor,&top_config,&top)==0&&
		window_create(compositor, &shell_config, &shell) == 0 &&
		window_compositor_active_desktop(compositor,&primary)==0&&
		window_desktop_create(compositor,1,&alternate)==0&&
		window_create_on_desktop(alternate,&alternate_config,&alternate_window)==0&&
		window_seat_create(compositor,window_seat_test_event,routed,&seat)==0&&
		window_seat_create(compositor,window_seat_test_event,routed,&duplicate)==EEXIST&&!duplicate,
		"one reusable input seat binds to a window compositor"
	);
	memzero(&production, sizeof(production));
	spinlock_init(&production.clients_lock);
	production.compositor=compositor;
	production.seat=seat;
	check(
		window_seat_clear_keyboard_focus(seat)==0&&
		window_seat_test_production_fallback(&production,seat,shell,top,routed),
		"ManagerAction injectInput routes only the trusted shell without focus"
	);
	check(window_destroy(shell)==0,"production shell fixture tears down before routing checks");
	shell=NULL;
	window_seat_test_reset(routed);
	check(
		window_seat_set_pointer_position(seat,5,2)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_MOTION&&
		routed->events[1].target.config.id==602&&
		routed->events[1].region==WINDOW_HIT_CLIENT&&
		routed->events[1].local_x==0&&routed->events[1].local_y==0,
		"pointer hit testing reports client coordinates through window decorations"
	);
	check(
		window_seat_add_input(seat,gamepad)==0,
		"the gamepad source attaches to the focused seat"
	);
	check(
		window_seat_add_input(seat,stylus_touch)==0,
		"the mixed direct touchscreen and pen source attaches to the focused seat"
	);
	check(
		window_seat_set_keyboard_focus(seat,top)==0,
		"the gamepad source follows the focused application window"
	);
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[2];
		bool sent=window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TRACKING_ID,11)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TOOL_TYPE,MT_TOOL_FINGER)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_POSITION_X,2)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_POSITION_Y,2)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(sent&&window_seat_test_touches(routed,touches,2)==1&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN,
			"a finger contact on a pen-capable direct touchscreen remains a touch path");
	}
	check(
		window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TRACKING_ID,-1)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0,
		"the baseline finger contact is released before the pen-hover case");
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[2];
		bool sent=
			window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOOL_PEN,1)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TRACKING_ID,12)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TOOL_TYPE,MT_TOOL_FINGER)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_POSITION_X,5)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_POSITION_Y,4)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(sent&&window_seat_test_touches(routed,touches,2)==1&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN,
			"a finger contact remains touch while a pen is hovering");
		check(
			window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TRACKING_ID,-1)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0&&
			window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOOL_PEN,0)==0,
			"a hovering pen contact can be released after a finger contact");
	}
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOOL_PEN,1)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_MT_TOOL_TYPE,MT_TOOL_PEN)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_X,4)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_ABS,ABS_Y,3)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOUCH,1)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOUCH,0)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_KEY,BTN_TOOL_PEN,0)==0&&
		window_seat_test_input(seat,stylus_touch,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count&&routed->events[0].type==WINDOW_SEAT_EVENT_STYLUS_DOWN,
		"a pen contact on the same device remains a stylus path");
	{
		input_event_data relative={
			.timestamp_ms=1,.sequence=1,.type=EV_REL,.code=REL_X,.value=2,
		};
		window_seat_test_reset(routed);
		check(
			window_seat_inject_pointer_input(seat,top,&relative)==0&&
			window_seat_inject_pointer_input(seat,bottom,&relative)==EACCES,
			"trusted touchpad injection stays on the focused destination output"
		);
	}
	window_seat_test_reset(routed);
	check(
		window_seat_inject_key_to_window(seat,top,KEY_A,true)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_KEY&&
		routed->events[0].target.config.id==602&&routed->events[0].input.synthetic,
		"manager key injection is marked synthetic"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_inject_device_input(seat,top,&(input_event_data){
			.type=EV_ABS,.code=ABS_MT_POSITION_X,.value=100,
		}, WINDOW_INPUT_SOURCE_TOUCHSCREEN, &(input_id){0}, false) == 0 &&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_DEVICE_INPUT&&
		routed->events[0].target.config.id==602&&routed->events[0].input.synthetic,
		"manager raw input injection is marked synthetic"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,gamepad,routed,EV_ABS,ABS_X,20000)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_GAMEPAD&&
		routed->events[0].target.config.id==602&&
		routed->events[0].input.code==ABS_X&&routed->events[0].input.value==20000&&
		!routed->events[0].input.synthetic,
		"gamepad stick axes reach the focused window with their Linux values"
	);
	gamepad_instance=routed->events[0].source_instance;
	check(gamepad_instance!=0,"gamepad events carry a stable source identity");
	check(
		routed->events[0].input.minimum==-32768&&
		routed->events[0].input.maximum==32767,
		"gamepad axes carry their descriptor range to the focused window"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,gamepad,routed,EV_KEY,BTN_TL,1)==0&&
		window_seat_test_input(seat,gamepad,routed,EV_ABS,ABS_Z,255)==0&&
		window_seat_test_input(seat,gamepad,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==3&&routed->events[0].input.code==BTN_TL&&
		routed->events[1].input.code==ABS_Z&&
		routed->events[2].input.type==EV_SYN,
		"gamepad shoulder, trigger and report-boundary events stay ordered"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_add_input(seat,second_gamepad)==0&&
		window_seat_test_input(seat,second_gamepad,routed,EV_ABS,ABS_X,20000)==0&&
		routed->count==1&&routed->events[0].source_instance!=gamepad_instance,
		"two gamepads keep independent source identities"
	);
	second_gamepad_instance=routed->events[0].source_instance;
	window_seat_test_reset(routed);
	check(
		window_seat_set_keyboard_focus(seat,bottom)==0&&routed->count>=1&&
		routed->events[0].type==WINDOW_SEAT_EVENT_GAMEPAD&&
		routed->events[0].input.type==EV_SYN&&
		routed->events[0].target.config.id==602,
		"focus loss sends a gamepad reset to the old focused window"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_remove_input(seat,second_gamepad)==0&&routed->count>=1&&
		routed->events[0].type==WINDOW_SEAT_EVENT_GAMEPAD&&
		routed->events[0].input.type==EV_SYN&&
		routed->events[0].input.code==SYN_DROPPED&&
		routed->events[0].source_instance==second_gamepad_instance&&
		routed->events[0].target.config.id==601,
		"unplugging an unfocused gamepad resets only its current target"
	);
	check(
		window_seat_set_keyboard_focus(seat,top)==0,
		"gamepad lifecycle test restores keyboard focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,gamepad,routed,EV_SYN,SYN_DROPPED,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_GAMEPAD&&
		routed->events[0].input.type==EV_SYN&&
		routed->events[0].input.code==SYN_DROPPED,
		"a dropped gamepad frame is visible so clients can neutralize controls"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_remove_input(seat,gamepad)==0&&routed->count>=1&&
		routed->events[0].type==WINDOW_SEAT_EVENT_GAMEPAD&&
		routed->events[0].input.type==EV_SYN&&
		routed->events[0].input.code==SYN_DROPPED,
		"removing a gamepad source delivers a reset to the focused window"
	);
	window_seat_test_reset(routed);
	check(window_seat_set_keyboard_focus(seat, top) == 0,
		"pointer-class dial setup establishes keyboard focus");
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_REL,REL_DIAL,2)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_ROTARY&&
		routed->events[0].target.config.id==602,
		"a pointer-class device dial still follows keyboard focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_ABS,ABS_RUDDER,127)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==0,
		"the first absolute Dial sample establishes a baseline without a rotary event"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_ABS,ABS_RUDDER,0)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_ROTARY&&
		routed->events[0].input.type==EV_REL&&
		routed->events[0].input.code==REL_DIAL&&
		routed->events[0].input.value==1&&
		routed->events[0].target.config.id==602,
		"an absolute Dial wrap from max to zero becomes one focused rotary step"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_ABS,ABS_RUDDER,127)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].input.value==-1,
		"an absolute Dial reverse wrap produces a negative rotary step"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_set_keyboard_focus(seat,bottom)==0,
		"switching keyboard focus requests a fresh absolute Dial baseline"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_ABS,ABS_RUDDER,0)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==0,
		"the first absolute Dial sample after focus switching is not stale motion"
	);
	check(window_seat_set_keyboard_focus(seat,top)==0,
		"restoring keyboard focus preserves the fresh absolute Dial baseline");
	window_seat_test_reset(routed);
	check(
		window_seat_test_hid_absolute(seat,routed),
		"an absolute HID Dial descriptor reaches the focused window as rotary steps"
	);
	window_seat_test_reset(routed);
	check(
		window_move(top,20,20)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[0].target.config.id==602&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].target.config.id==601&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==601,
		"moving a hit window away retargets the stationary pointer before returning"
	);
	window_seat_test_reset(routed);
	check(
		window_move(top,4,1)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[0].target.config.id==601&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].target.config.id==602&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==602,
		"moving a window under a stationary pointer immediately establishes its hit target"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,1)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.pointer_grab_id==602&&state.pointer_button_count==1,
		"desktop transition setup establishes keyboard focus and an implicit pointer grab"
	);
	window_seat_test_reset(routed);
	check(
		window_desktop_activate(alternate)==0&&routed->count==4&&
		routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_CANCEL&&
		routed->events[2].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[2].target.config.id==602&&
		routed->events[3].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[3].target.config.id==603&&window_seat_get_state(seat,&state)==0&&
		state.keyboard_focus_id==WINDOW_SEAT_TARGET_NONE&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE&&state.pointer_button_count==0&&
		state.pointer_focus_id==603,
		"desktop activation synchronously clears old focus and grab before entering the new desktop"
	);
	window_seat_test_reset(routed);
	check(
		window_desktop_activate(primary)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[0].target.config.id==603&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].target.config.id==602&&
		window_destroy(alternate_window)==0&&window_desktop_destroy(alternate)==0,
		"returning desktops retargets the stationary pointer and releases the inactive desktop"
	);
	alternate_window=NULL;
	alternate=NULL;
	window_desktop_put(primary);
	primary=NULL;
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,1)==0&&routed->count==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==2&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_BUTTON&&
		routed->events[1].target.config.id==602&&window_seat_get_state(seat,&state)==0&&
		state.keyboard_focus_id==602&&state.pointer_grab_id==602&&state.pointer_button_count==1,
		"the first pointer button focuses its hit window and starts an implicit grab"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_REL,REL_X,6)==0&&routed->count==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_MOTION&&
		routed->events[0].target.config.id==602&&routed->events[0].global_x==11&&
		routed->events[0].local_x==6,
		"pointer motion remains routed to the grabbed window outside its frame"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,keyboard,routed,EV_KEY,KEY_A,1)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_KEY&&
		routed->events[0].target.config.id==602&&routed->events[0].input.code==KEY_A,
		"keyboard input follows explicit pointer-established focus"
	);
	check(
		window_create(compositor,&ime_config,&ime_window)==0&&
		window_seat_set_keyboard_focus(seat,ime_window)==0,
		"controller IME focus is a distinct trusted window role"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,gamepad,routed,EV_KEY,BTN_SOUTH,1)==0&&
		routed->count==1&&routed->events[0].target.config.id==605,
		"a controller press is consumed while the IME owns keyboard focus"
	);
	check(
		window_seat_set_keyboard_focus(seat,bottom)==0,
		"focus handoff from the controller IME reaches the application"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,gamepad,routed,EV_KEY,BTN_SOUTH,0)==0&&
		routed->count==0,
		"a controller release consumed by the IME is suppressed after focus handoff"
	);
	check(
		window_seat_set_keyboard_focus(seat,top)==0,
		"restoring application focus after controller release suppression succeeds"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_remove_input(seat,gamepad)==0,
		"the controller gamepad source detaches after IME release suppression"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,0)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==3&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_BUTTON&&
		routed->events[0].target.config.id==602&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[2].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[2].target.config.id==601&&window_seat_get_state(seat,&state)==0&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE&&state.pointer_focus_id==601,
		"releasing the final button ends the grab and retargets pointer focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,keyboard,routed,EV_REL,REL_DIAL,-3)==0&&
		window_seat_test_input(seat,keyboard,routed,EV_REL,REL_DIAL,1)==0&&!routed->count&&
		window_seat_test_input(seat,keyboard,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_ROTARY&&
		routed->events[0].target.config.id==602&&routed->events[0].input.type==EV_REL&&
		routed->events[0].input.code==REL_DIAL&&routed->events[0].input.value==-2&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==601,
		"dial detents are delivered once per report to keyboard focus, independent of hover"
	);
	window_seat_test_reset(routed);
	check(window_seat_clear_keyboard_focus(seat)==0,
		"clearing focus prepares the dial no-focus case");
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,keyboard,routed,EV_REL,REL_DIAL,1)==0&&
		window_seat_test_input(seat,keyboard,routed,EV_SYN,SYN_REPORT,0)==0&&
		!routed->count&&window_seat_set_keyboard_focus(seat,top)==0,
		"dial detents are dropped while the seat has no keyboard focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,keyboard,routed,EV_REL,REL_DIAL,1)==0&&
		window_seat_test_input(seat,keyboard,routed,EV_SYN,SYN_DROPPED,0)==0&&
		window_seat_test_input(seat,keyboard,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_RESET,
		"dropping a partial input report discards its dial steps"
	);
	window_seat_test_reset(routed);
	spinlock_lock(&compositor->lock);
	compositor->updating=true;
	spinlock_unlock(&compositor->lock);
	check(
		window_seat_set_keyboard_focus(seat,bottom)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT&&
		routed->events[1].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==601,
		"explicit keyboard focus remains available during a compositor update"
	);
	spinlock_lock(&compositor->lock);
	compositor->updating=false;
	compositor->committing=true;
	spinlock_unlock(&compositor->lock);
	window_seat_test_reset(routed);
	check(
		window_seat_set_keyboard_focus(seat,top)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT&&
		routed->events[1].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_IN&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602,
		"explicit keyboard focus remains available during a compositor commit"
	);
	spinlock_lock(&compositor->lock);
	compositor->committing=false;
	spinlock_unlock(&compositor->lock);
	window_seat_test_reset(routed);
	check(
		window_seat_set_pointer_position(seat,5,2)==0&&
		window_seat_set_keyboard_focus(seat,top)==0&&
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,1)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.pointer_focus_id==602&&state.pointer_grab_id==602&&
		state.pointer_button_count==1,
		"visibility replay setup gives the focused window a pointer grab"
	);
	spinlock_lock(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock(&compositor->lock);
	window_seat_test_reset(routed);
	check(
		window_set_visible(top,false)==0&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.pointer_grab_id==602&&state.pointer_button_count==1,
		"hiding a focused window queues its visibility during a commit"
	);
	window_seat_test_reset(routed);
	window_end_commit(compositor);
	check(
		routed->count>=3&&window_seat_get_state(seat,&state)==0&&
		state.keyboard_focus_id==WINDOW_SEAT_TARGET_NONE&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE&&
		state.pointer_button_count==0&&state.pointer_focus_id==601,
		"visibility replay refreshes focus and pointer grabs before dispatch"
	);
	check(
		window_set_visible(top,true)==0,
		"visibility replay seat fixture restores the focused window"
	);
	spinlock_lock(&compositor->lock);
	top->input_ignore=true;
	spinlock_unlock(&compositor->lock);
	check(
		window_seat_refresh(seat)==0&&window_seat_get_state(seat,&state)==0&&
		state.pointer_focus_id==601,
		"visibility replay fixture restores the prior pointer target"
	);
	check(
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_DROPPED,0)==0&&
		window_seat_get_state(seat,&state)==0&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE&&
		state.pointer_button_count==0,
		"visibility replay fixture clears the prior pointer grab"
	);
	spinlock_lock(&compositor->lock);
	top->input_ignore=false;
	spinlock_unlock(&compositor->lock);
	check(
		window_seat_set_pointer_position(seat,11,2)==0&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==601,
		"visibility replay fixture restores the prior pointer position"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_set_keyboard_focus(seat,top)==0&&
		window_create(compositor,&no_focus_config,&no_focus)==0&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602,
		"creating an input window that ignores keyboard focus preserves the application focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_set_keyboard_focus(seat,no_focus)==0&&routed->count==0&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602,
		"explicit focus requests cannot move keyboard focus to a no-keyboard-focus window"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,1)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==3&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[0].target.config.id==601&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].target.config.id==604&&
		routed->events[2].type==WINDOW_SEAT_EVENT_POINTER_BUTTON&&
		routed->events[2].target.config.id==604&&
		routed->events[2].target.config.keyboard_focus_ignore&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.pointer_grab_id==604&&state.pointer_button_count==1,
		"pointer presses and grabs reach a no-keyboard-focus window without stealing keyboard focus"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,keyboard,routed,EV_KEY,KEY_A,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_KEY&&
		routed->events[0].target.config.id==602,
		"a key tap on the no-keyboard-focus emulated-input window reaches the target application"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,0)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_BUTTON&&
		routed->events[0].target.config.id==604&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE,
		"releasing a no-keyboard-focus pointer grab preserves keyboard focus"
	);
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[2];
		bool sent=window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,6)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_X,10)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_Y,1)==0&&
			window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(
			sent&&window_seat_test_touches(routed,touches,2)==1&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&touches[0]->target.config.id==604&&
			window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
			state.active_touches==1,
			"direct touch reaches a no-keyboard-focus window without stealing application focus"
		);
	}
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,-1)==0&&
		window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_TOUCH_UP&&
		routed->events[0].target.config.id==604&&
		window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
		state.active_touches==0&&window_destroy(no_focus)==0,
		"ending direct touch on a no-keyboard-focus window leaves the application focused"
	);
	no_focus=NULL;
	{
		window_seat_state before;
		bool changed=false;
		check(
			window_seat_set_keyboard_focus(seat,top)==0&&window_seat_get_state(seat,&before)==0&&
			window_seat_set_keyboard_focusable(seat,top,false,&changed)==0&&changed&&
			window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id!=602&&
			state.focus_serial!=before.focus_serial,
			"a focused window that stops taking keys hands focus on"
		);
		check(
			window_seat_get_state(seat,&before)==0&&
			window_seat_set_keyboard_focusable(seat,top,false,&changed)==0&&!changed&&
			window_seat_set_keyboard_focusable(seat,top,true,&changed)==0&&changed&&
			window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==before.keyboard_focus_id&&
			state.focus_serial==before.focus_serial,
			"a repeated setting changes nothing and becoming focusable takes no focus"
		);
		check(
			window_seat_set_keyboard_focusable(seat,bottom,false,&changed)==0&&
			window_seat_set_keyboard_focus(seat,top)==0&&window_set_modal(top,true)==0&&
			window_seat_set_keyboard_focusable(seat,bottom,true,&changed)==0&&changed&&
			window_seat_set_keyboard_focus(seat,bottom)!=0&&
			window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==602&&
			window_set_modal(top,false)==0,
			"a window cannot take focus from under a modal by becoming focusable"
		);
	}
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_KEY,BTN_LEFT,1)==0&&
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_KEY,BTN_LEFT,1)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		window_seat_get_state(seat,&state)==0&&state.pointer_grab_id==601&&
		state.pointer_button_count==2,
		"buttons from two pointer devices contribute independently to one seat grab"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,mouse,routed,EV_SYN,SYN_DROPPED,0)==0&&
		routed->count==0&&window_seat_get_state(seat,&state)==0&&
		state.pointer_grab_id==601&&state.pointer_button_count==1,
		"resetting one pointer source preserves another source's active button and grab"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,second_mouse,routed,EV_KEY,BTN_LEFT,0)==0&&
		window_seat_test_input(seat,second_mouse,routed,EV_SYN,SYN_REPORT,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_BUTTON&&
		window_seat_get_state(seat,&state)==0&&state.pointer_button_count==0&&
		state.pointer_grab_id==WINDOW_SEAT_TARGET_NONE,
		"the remaining pointer source releases the shared grab normally"
	);
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[2];
		bool sent=window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,7)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_X,1)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_Y,6)==0&&
			window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(
			sent&&window_seat_test_touches(routed,touches,2)==1&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&touches[0]->target.config.id==601&&
			window_seat_get_state(seat,&state)==0&&state.keyboard_focus_id==601&&state.active_touches==1,
			"a direct-touch contact focuses and grabs the window hit at touch down"
		);
	}
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[2];
		bool sent=window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_X,5)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_Y,2)==0&&
			window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(
			sent&&window_seat_test_touches(routed,touches,2)==1&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_MOTION&&touches[0]->target.config.id==601&&
			touches[0]->global_x==5&&touches[0]->global_y==2,
			"an active touch remains routed to its down target while crossing another window"
		);
	}
	window_seat_test_reset(routed);
	{
		const window_seat_event*touches[3];
		bool sent=window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,8)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_X,1)==0&&
			window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_Y,6)==0&&
			window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0;
		check(
			sent&&window_seat_test_touches(routed,touches,3)==2&&
			touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_CANCEL&&touches[0]->target.config.id==601&&
			touches[1]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&touches[1]->target.config.id==601&&
			window_seat_get_state(seat,&state)==0&&state.active_touches==1,
			"reusing an active multitouch slot cancels the old contact before delivering the replacement"
		);
	}
	window_seat_test_reset(routed);
	check(
		window_seat_test_input(seat,touch,routed,EV_SYN,SYN_DROPPED,0)==0&&
		routed->count==1&&routed->events[0].type==WINDOW_SEAT_EVENT_TOUCH_CANCEL&&
		routed->events[0].target.config.id==601&&window_seat_get_state(seat,&state)==0&&
		state.active_touches==0,
		"SYN_DROPPED cancels delivered contacts instead of leaving a stale touch grab"
	);
	window_seat_test_reset(routed);
	check(
		window_set_visible(bottom,false)==0&&
		routed->count==2&&routed->events[0].type==WINDOW_SEAT_EVENT_KEYBOARD_FOCUS_OUT&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		window_seat_get_state(seat,&state)==0&&
		state.keyboard_focus_id==WINDOW_SEAT_TARGET_NONE&&state.pointer_focus_id==WINDOW_SEAT_TARGET_NONE&&
		window_seat_test_input(seat,keyboard,routed,EV_KEY,KEY_A,0)==0&&
		routed->count==3&&routed->events[2].type==WINDOW_SEAT_EVENT_KEYBOARD_KEY&&
		!routed->events[2].has_target&&routed->events[2].input.code==KEY_A&&
		window_set_visible(bottom,true)==0,
		"hidden windows lose input targets while unfocused keyboard events remain available to the manager"
	);
	window_seat_test_reset(routed);
	routed->reenter_on_event=true;
	check(
		window_seat_set_pointer_position(seat,1,1)==0&&routed->reenter_result==0&&
		routed->count==2&&routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_MOTION&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_MOTION&&
		routed->events[1].global_x==2,
		"seat-owned event queuing preserves callback order across reentrant routing"
	);
	window_seat_test_reset(routed);
	routed->destroy_on_event=true;
	check(
		window_seat_set_pointer_position(seat,3,1)==0&&routed->count==1&&
		routed->destroy_result==EBUSY&&window_seat_get_state(seat,&state)==0,
		"seat destruction is rejected while its event callback is dispatching"
	);
	window_seat_test_reset(routed);
	check(
		window_seat_set_pointer_position(seat,5,2)==0&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==602,
		"the pointer can select a window immediately before its destruction"
	);
	window_seat_test_reset(routed);
	check(
		window_destroy(top)==0&&routed->count==2&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		routed->events[0].target.config.id==602&&
		routed->events[1].type==WINDOW_SEAT_EVENT_POINTER_ENTER&&
		routed->events[1].target.config.id==601&&
		window_seat_get_state(seat,&state)==0&&state.pointer_focus_id==601,
		"destroying the current hit target immediately retargets the pointer to the lower window"
	);
	top=NULL;
	check(
		window_seat_set_keyboard_focus(seat,bottom)==0,
		"explicit keyboard focus prepares a live target for shutdown cleanup"
	);
	check(
		window_desktop_create(compositor,2,&overflow_desktop)==0&&
		window_create_on_desktop(overflow_desktop,&alternate_config,&overflow_window)==0,
		"desktop activation test creates an inactive scene with a live seat target"
	);
	spinlock_lock(&compositor->lock);
	seat->event_tail=0;
	seat->event_count=WINDOW_SEAT_MAX_QUEUED_EVENTS;
	spinlock_unlock(&compositor->lock);
	check(
		window_desktop_activate(overflow_desktop)==EOVERFLOW,
		"desktop activation reports seat event queue overflow after changing visibility"
	);
	spinlock_lock(&compositor->lock);
	seat->event_tail=0;
	seat->event_count=0;
	spinlock_unlock(&compositor->lock);
	check(
		window_compositor_find_desktop(compositor,WINDOW_DESKTOP_ID_DEFAULT,&default_desktop)==0&&
		window_desktop_activate(default_desktop)==0&&window_destroy(overflow_window)==0&&
		window_desktop_destroy(overflow_desktop)==0,
		"a desktop with a reported seat overflow can still be restored and destroyed"
	);
	window_desktop_put(default_desktop);
	default_desktop=NULL;
	overflow_window=NULL;
	overflow_desktop=NULL;
	window_seat_test_reset(routed);
	check(
		window_seat_shutdown(seat)==0&&routed->count==1&&
		routed->events[0].type==WINDOW_SEAT_EVENT_POINTER_LEAVE&&
		window_seat_get_state(seat,&state)==0&&state.input_count==0&&
		state.keyboard_focus_id==WINDOW_SEAT_TARGET_NONE&&
		state.pointer_focus_id==WINDOW_SEAT_TARGET_NONE&&state.active_touches==0&&
		window_seat_shutdown(seat)==0&&
		window_seat_test_input(seat,mouse,routed,EV_REL,REL_X,1)==ENODEV&&
		window_destroy(bottom)==0&&
		window_destroy(ime_window)==0&&
		window_compositor_destroy(compositor)==EBUSY&&
		window_seat_destroy(seat)==0&&window_compositor_destroy(compositor)==0,
		"seat shutdown is idempotent, clears all input state, and blocks new routing before destruction"
	);
	display_test_release(&display.display);
	free(routed);
	free(mouse);
	free(second_mouse);
	free(keyboard);
	free(touch);
	free(gamepad);
	free(second_gamepad);
}

/* Touch panels and tablets report against the scanout, so a rotated output turns their positions. */
void test_window_seat_rotation(void){
	static const uint32_t rotations[]={0,90,180,270};
	/* The four corners of the 12x8 scanout ... */
	static const int corner[4][2]={{0,0},{11,0},{0,7},{11,7}};
	/* ... and where each lands on the logical output of every rotation. */
	static const int64_t landed[4][4][2]={
		{{0,0},{11,0},{0,7},{11,7}},
		{{0,11},{0,0},{7,11},{7,0}},
		{{11,7},{0,7},{11,0},{0,0}},
		{{7,0},{7,11},{0,0},{0,11}},
	};
	uint8_t output[12*8*3]={0};
	window_compositor*compositor=NULL;
	window_seat*seat=NULL;
	window*full=NULL;
	window_seat_test_state*routed=zalloc(sizeof(*routed));
	input_dev*touch=zalloc(sizeof(*touch)),*tablet=zalloc(sizeof(*tablet));
	display_test_state display={
		.modes={{
			.id=0,.width=12,.height=8,.stride=12*3,.buffer_length=sizeof(output),
			.format=FORMAT_RGB888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&display};
	window_config full_config={
		.id=701,.width=12,.height=8,.format=FORMAT_RGB888,.opacity=255,.visible=true,
	};
	int touch_id=20;
	if(unlikely(!routed||!touch||!tablet)){
		free(routed);free(touch);free(tablet);
		check(false,"rotated seat test allocates its input state");
		return;
	}
	touch->name="seat-rotation-touchscreen";
	touch->kind=INPUT_DEVICE_TOUCHSCREEN;
	touch->properties=INPUT_PROP_DIRECT;
	tablet->name="seat-rotation-tablet";
	tablet->kind=INPUT_DEVICE_TABLET;
	check(
		input_set_capability(touch,EV_KEY,BTN_TOUCH)==0&&
		input_set_abs_params(touch,ABS_MT_SLOT,0,1,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_TRACKING_ID,-1,65535,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_POSITION_X,0,11,0,0,0)==0&&
		input_set_abs_params(touch,ABS_MT_POSITION_Y,0,7,0,0,0)==0&&
		input_set_abs_params(tablet,ABS_X,0,11,0,0,0)==0&&
		input_set_abs_params(tablet,ABS_Y,0,7,0,0,0)==0&&
		display_device_init(&display.display,&dev,output,sizeof(output),display.modes,1,0)==0&&
		window_compositor_create(&dev,&compositor)==0&&
		window_create(compositor,&full_config,&full)==0&&
		window_seat_create(compositor,window_seat_test_event,routed,&seat)==0,
		"a rotated seat test binds a touchscreen and a tablet to a 12x8 scanout"
	);
	for(size_t r=0;seat&&r<ARRAY_SIZE(rotations);r++){
		bool swap=rotations[r]==90||rotations[r]==270;
		char name[112];
		/* The window fills the logical output of this rotation exactly. */
		snprintf(name,sizeof(name),"rotation %u turns the output and fits a %dx%d window",
			(unsigned)rotations[r],swap?8:12,swap?12:8);
		check(display_set_rotation_override(&dev,true,rotations[r])==0&&
			window_resize(full,swap?8:12,swap?12:8)==0,name);
		for(size_t c=0;c<ARRAY_SIZE(corner);c++){
			const window_seat_event*touches[2];
			window_seat_state state;
			bool sent;
			window_seat_test_reset(routed);
			sent=window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_SLOT,0)==0&&
				window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,touch_id++)==0&&
				window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_X,corner[c][0])==0&&
				window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_POSITION_Y,corner[c][1])==0&&
				window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0)==0;
			snprintf(name,sizeof(name),"rotation %u turns scanout touch %d,%d into logical %d,%d",
				(unsigned)rotations[r],corner[c][0],corner[c][1],
				(int)landed[r][c][0],(int)landed[r][c][1]);
			check(sent&&window_seat_test_touches(routed,touches,2)==1&&
				touches[0]->type==WINDOW_SEAT_EVENT_TOUCH_DOWN&&touches[0]->target.config.id==701&&
				touches[0]->global_x==landed[r][c][0]&&touches[0]->global_y==landed[r][c][1],name);
			(void)window_seat_test_input(seat,touch,routed,EV_ABS,ABS_MT_TRACKING_ID,-1);
			(void)window_seat_test_input(seat,touch,routed,EV_SYN,SYN_REPORT,0);
			sent=window_seat_test_input(seat,tablet,routed,EV_ABS,ABS_X,corner[c][0])==0&&
				window_seat_test_input(seat,tablet,routed,EV_ABS,ABS_Y,corner[c][1])==0&&
				window_seat_test_input(seat,tablet,routed,EV_SYN,SYN_REPORT,0)==0;
			snprintf(name,sizeof(name),"rotation %u turns scanout tablet %d,%d into logical %d,%d",
				(unsigned)rotations[r],corner[c][0],corner[c][1],
				(int)landed[r][c][0],(int)landed[r][c][1]);
			check(sent&&window_seat_get_state(seat,&state)==0&&
				state.pointer_x==landed[r][c][0]&&state.pointer_y==landed[r][c][1],name);
		}
	}
	if(seat)(void)window_seat_destroy(seat);
	if(full)(void)window_destroy(full);
	if(compositor)(void)window_compositor_destroy(compositor);
	(void)display_set_rotation_override(&dev,false,0);
	display_test_release(&display.display);
	free(routed);
	free(touch);
	free(tablet);
}
