/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static const uint8_t input_image[]={
	'P','6','\n','1',' ','1','\n','2','5','5','\n',10,20,30,
};
static image_viewer_test_backend input_backend;
static gui_image_viewer input_viewer;

static struct window_event input_event(
	uint32_t type,int64_t x,int64_t y,uint16_t code,int32_t value
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=1,
		.input={
			.local_x=x,
			.local_y=y,
			.input_type=type==WINDOW_EVENT_KEYBOARD_KEY||
				type==WINDOW_EVENT_POINTER_BUTTON?EV_KEY:
				type==WINDOW_EVENT_POINTER_AXIS?EV_REL:EV_ABS,
			.input_code=code,
			.input_value=value,
		},
	};
}

static int send_event(gui_image_viewer*viewer,struct window_event*event){
	return gui_image_viewer_handle_window_event(viewer,event,640,400);
}

static void setup_viewer(
	gui_image_viewer*viewer,image_viewer_test_backend*backend
){
	const char*paths[]={"one.ppm","two.ppm"};
	*backend=(image_viewer_test_backend){
		.data=input_image,
		.length=sizeof(input_image),
	};
	image_viewer_test_check(gui_image_viewer_init(
		viewer,&image_viewer_test_backend_ops,backend
	)==0&&gui_image_viewer_set_files(viewer,paths,2,0)==0&&
		gui_image_viewer_load_current(viewer)>0,"input fixture loads two navigable images");
}

static void test_keyboard_routing(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	setup_viewer(viewer,backend);
	event=input_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_RIGHT,1);
	event.flags=0;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->current==0,
		"keyboard input without a routed target is ignored");
	event.flags=WINDOW_EVENT_HAS_TARGET,event.version++;
	errno=0;
	image_viewer_test_check(send_event(viewer,&event)<0&&errno==EPROTO,
		"input rejects a mismatched Window ABI version");
	event.version=WINDOW_ABI_VERSION;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->current==1,
		"Right selects the next image");
	event.input.input_code=KEY_LEFTCTRL;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->control_pressed,
		"Control press updates modifier state");
	event.input.input_code=KEY_LEFT,event.input.input_value=1;
	image_viewer_test_check(send_event(viewer,&event)>=0&&viewer->current==1,
		"Control plus Left pans without changing the selected file");
	event=input_event(WINDOW_EVENT_KEYBOARD_FOCUS_OUT,0,0,0,0);
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->focused&&
		!viewer->control_pressed,"focus loss clears transient input state");
	event=input_event(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0,0,0,0);
	send_event(viewer,&event);
	event=input_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_Q,1);
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->quit_requested,
		"Q requests viewer termination");
	gui_image_viewer_destroy(viewer);
}

static void test_pointer_toolbar_and_wheel(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	image_viewer_layout layout;
	struct window_event event;
	int64_t x,y;
	setup_viewer(viewer,backend);
	image_viewer_layout_compute(&layout,640,400);
	x=(int64_t)layout.buttons[3].x+layout.buttons[3].width/2U;
	y=(int64_t)layout.buttons[3].y+layout.buttons[3].height/2U;
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,x,y,BTN_LEFT,1);
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->pointer_toolbar&&
		viewer->pointer_action==GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,
		"toolbar press records a pending hit-tested action");
	event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->pointer_toolbar&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM,
		"toolbar release over the same button dispatches and clears pointer state");
	event=input_event(WINDOW_EVENT_POINTER_AXIS,200,200,REL_WHEEL,-1);
	{
		uint32_t before=viewer->zoom_milli;
		image_viewer_test_check(send_event(viewer,&event)>0&&viewer->zoom_milli<before,
			"wheel input changes zoom through the pointer axis stream");
	}
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,
		layout.content.x+10,layout.content.y+10,BTN_LEFT,1);
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->pointer_panning,
		"primary press in the content region begins panning");
	event.type=WINDOW_EVENT_POINTER_CANCEL,event.input.input_type=EV_ABS;
	image_viewer_test_check(send_event(viewer,&event)==0&&!viewer->pointer_panning&&
		!viewer->pointer_down,"pointer cancellation clears drag state");
	gui_image_viewer_destroy(viewer);
}

static void test_touch_slots_and_overflow(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	setup_viewer(viewer,backend);
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,100,100,BTN_TOUCH,1);
	event.input.slot=3;
	image_viewer_test_check(send_event(viewer,&event)>=0&&viewer->touch_active&&
		viewer->touch_slot==3,"the first touch contact becomes the active drag slot");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0,event.input.slot=4;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_active,
		"a different touch slot cannot release the active contact");
	event.input.slot=3;
	image_viewer_test_check(send_event(viewer,&event)>=0&&!viewer->touch_active,
		"the matching touch slot completes the gesture");
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,100,100,BTN_TOUCH,1);
	event.input.slot=7;
	image_viewer_test_check(send_event(viewer,&event)>=0&&viewer->touch_active,
		"a second gesture captures its own touch slot");
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.input_value=0,event.input.slot=8;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_active,
		"a different touch slot cannot cancel the active contact");
	event.input.slot=7;
	image_viewer_test_check(send_event(viewer,&event)==0&&!viewer->touch_active&&
		!viewer->pointer_down&&!viewer->pointer_panning,
		"the matching touch slot cancels and clears the gesture");
	viewer->pointer_down=true,viewer->control_pressed=true;
	event=input_event(WINDOW_EVENT_CONFIGURE,0,0,0,0);
	event.flags=WINDOW_EVENT_OVERFLOW;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->pointer_down&&
		!viewer->control_pressed,"event overflow resets transient state before configure handling");
	gui_image_viewer_destroy(viewer);
}

void image_viewer_input_selftest(void){
	test_keyboard_routing();
	test_pointer_toolbar_and_wheel();
	test_touch_slots_and_overflow();
}
