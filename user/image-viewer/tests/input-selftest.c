/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<string.h>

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
	event.input.input_code=REL_WHEEL_HI_RES,event.input.input_value=60;
	{
		uint32_t before=viewer->zoom_milli;
		image_viewer_test_check(send_event(viewer,&event)==0&&
			viewer->zoom_milli==before&&viewer->wheel_input.vertical_remainder==60,
			"partial high-resolution wheel input does not over-zoom the image");
		image_viewer_test_check(send_event(viewer,&event)>0&&
			viewer->zoom_milli>before&&!viewer->wheel_input.vertical_remainder,
			"two high-resolution half-detents zoom the image once");
	}
	image_viewer_test_check(gui_image_viewer_set_zoom(viewer,1000,640,400)>0&&
		viewer->zoom_milli==1000,"multi-detent fixture starts below the zoom limit");
	event.input.input_value=2*GUI_SCROLL_WHEEL_HI_RES_UNITS;
	{
		uint32_t before=viewer->zoom_milli;
		uint32_t once=(uint32_t)(((uint64_t)before*5U+3U)/4U);
		uint32_t twice=(uint32_t)(((uint64_t)once*5U+3U)/4U);
		image_viewer_test_check(send_event(viewer,&event)>0&&
			viewer->zoom_milli==twice,
			"multi-detent high-resolution input preserves every zoom step");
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

static void test_open_dialog_keyboard(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	gui_color*visible;
	setup_viewer(viewer,backend);
	visible=viewer->image.pixels;
	event=input_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_LEFTCTRL,1);
	send_event(viewer,&event);
	event.input.input_code=KEY_O;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->open_dialog&&
		viewer->image.pixels==visible&&!strcmp(viewer->prompt.text,"one.ppm"),
		"Ctrl+O opens a modal path prompt without disturbing the current image");
	event.input.input_code=KEY_LEFTCTRL,event.input.input_value=0;
	send_event(viewer,&event);
	gui_text_edit_set_text(&viewer->prompt,"/opened.ppm",11);
	event=input_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_HOME,1);
	send_event(viewer,&event);
	event.input.input_code=KEY_DELETE;
	send_event(viewer,&event);
	event.input.input_code=KEY_SLASH;
	image_viewer_test_check(send_event(viewer,&event)>0&&
		!strcmp(viewer->prompt.text,"/opened.ppm")&&viewer->prompt.cursor==1,
		"the path prompt supports cursor movement, deletion, and printable insertion");
	backend->error=EACCES,backend->error_path="denied.ppm";
	gui_text_edit_set_text(&viewer->prompt,"denied.ppm",10);
	event.input.input_code=KEY_ENTER;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->open_dialog&&
		viewer->image.pixels==visible&&!strcmp(viewer->path,"one.ppm"),
		"a failed Enter submission leaves the dialog and visible image intact");
	backend->error=0;
	gui_text_edit_set_text(&viewer->prompt,"opened.ppm",10);
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->open_dialog&&
		!strcmp(viewer->path,"opened.ppm"),
		"Enter retries the corrected path and closes the dialog after success");
	gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,640,400);
	event.input.input_code=KEY_ESC;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->open_dialog&&
		!viewer->quit_requested,"Escape cancels the path prompt instead of quitting");
	gui_image_viewer_destroy(viewer);
}

static void test_open_dialog_pointer_and_touch(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	image_viewer_layout layout;
	struct window_event event;
	int64_t x,y;
	setup_viewer(viewer,backend);
	image_viewer_layout_compute(&layout,640,400);
	x=(int64_t)layout.buttons[7].x+layout.buttons[7].width/2U;
	y=(int64_t)layout.buttons[7].y+layout.buttons[7].height/2U;
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,x,y,BTN_LEFT,1);
	send_event(viewer,&event);
	event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->open_dialog,
		"the Open toolbar button exposes the same modal path prompt");
	gui_text_edit_set_text(&viewer->prompt,"abcdef",6);
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,layout.dialog_field.x+4,
		layout.dialog_field.y+layout.dialog_field.height/2U,BTN_LEFT,1
	);
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->prompt.cursor==0,
		"a primary click in the path field positions its caret");
	event.input.input_value=0;
	send_event(viewer,&event);
	event=input_event(
		WINDOW_EVENT_POINTER_BUTTON,layout.dialog_cancel.x+4,
		layout.dialog_cancel.y+4,BTN_LEFT,1
	);
	send_event(viewer,&event);
	event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->open_dialog,
		"the pointer Cancel control dismisses the modal prompt");
	gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,640,400);
	gui_text_edit_set_text(&viewer->prompt,"touch.ppm",9);
	event=input_event(
		WINDOW_EVENT_TOUCH_DOWN,layout.dialog_open.x+4,
		layout.dialog_open.y+4,BTN_TOUCH,1
	);
	event.input.slot=14;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->open_dialog&&
		!strcmp(viewer->path,"touch.ppm"),
		"touch activation submits the path through the dialog Open control");
	gui_image_viewer_destroy(viewer);
}

static void test_content_double_tap(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	setup_viewer(viewer,backend);
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,220,180,BTN_LEFT,1);
	event.input.timestamp_ms=1000;
	send_event(viewer,&event);
	event.input.input_value=0,event.input.timestamp_ms=1010;
	image_viewer_test_check(send_event(viewer,&event)==0&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT,
		"a single stationary content click keeps fit zoom unchanged");
	event.input.input_value=1,event.input.timestamp_ms=1200;
	send_event(viewer,&event);
	event.input.input_value=0,event.input.timestamp_ms=1210;
	image_viewer_test_check(send_event(viewer,&event)>0&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL,
		"a nearby second mouse click toggles from fit to actual size");
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,260,190,BTN_TOUCH,1);
	event.input.slot=20,event.input.timestamp_ms=2000;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	event.input.timestamp_ms=2010;
	image_viewer_test_check(send_event(viewer,&event)==0&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL,
		"a single touch tap does not inherit the prior mouse click sequence");
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,262,192,BTN_TOUCH,1);
	event.input.slot=21,event.input.timestamp_ms=2200;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	event.input.timestamp_ms=2210;
	image_viewer_test_check(send_event(viewer,&event)>0&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT,
		"a nearby second touch tap toggles actual size back to fit");
	event=input_event(WINDOW_EVENT_POINTER_BUTTON,180,160,BTN_LEFT,1);
	event.input.timestamp_ms=3000;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_POINTER_MOTION,event.input.input_type=EV_ABS;
	event.input.local_x+=IMAGE_VIEWER_TAP_DISTANCE+1U;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_POINTER_BUTTON,event.input.input_type=EV_KEY;
	event.input.input_value=0,event.input.timestamp_ms=3010;
	image_viewer_test_check(send_event(viewer,&event)>=0&&
		!viewer->last_tap_time&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT,
		"content dragging clears the tap sequence instead of toggling zoom");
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
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,100,100,BTN_TOUCH,1);
	event.input.slot=9;
	send_event(viewer,&event);
	event.input.slot=10,event.input.local_x=200;
	send_event(viewer,&event);
	viewer->control_pressed=true;
	event=input_event(WINDOW_EVENT_CONFIGURE,0,0,0,0);
	event.flags=WINDOW_EVENT_OVERFLOW;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->pointer_down&&
		!viewer->control_pressed&&!viewer->touch_active&&!viewer->touch_secondary_active&&
		!viewer->touch_pinching,"event overflow resets every transient gesture before configure handling");
	gui_image_viewer_destroy(viewer);
}

static void test_touch_pinch_and_release(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	setup_viewer(viewer,backend);
	gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ACTUAL,640,400);
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,100,120,BTN_TOUCH,1);
	event.input.slot=3;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_active&&
		viewer->touch_swipe_candidate==false,"the primary content touch begins a non-fit gesture");
	event.input.slot=4,event.input.local_x=200;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_secondary_active&&
		viewer->touch_pinching&&viewer->touch_multitouch,
		"a second content touch starts a two-slot pinch gesture");
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.local_x=300,event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)>0&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM&&viewer->zoom_milli==2000,
		"secondary-slot motion scales zoom from the initial pinch distance");
	event.input.slot=3,event.input.local_x=50;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->zoom_milli==2500,
		"primary-slot motion also updates an active pinch");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_active&&
		viewer->touch_slot==4&&!viewer->touch_secondary_active&&viewer->pointer_panning,
		"releasing the primary pinch slot promotes the remaining contact");
	event.input.slot=4,event.input.local_x=300;
	image_viewer_test_check(send_event(viewer,&event)>=0&&!viewer->touch_active&&
		!viewer->pointer_down,"the promoted contact can finish the gesture normally");
	gui_image_viewer_destroy(viewer);

	setup_viewer(viewer,backend);
	gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ACTUAL,640,400);
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,100,120,BTN_TOUCH,1);
	event.input.slot=5;
	send_event(viewer,&event);
	event.input.slot=6,event.input.local_x=200;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->touch_active&&
		!viewer->touch_secondary_active&&viewer->pointer_panning,
		"releasing the secondary pinch slot resumes primary-contact panning");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT,event.input.slot=5;
	image_viewer_test_check(send_event(viewer,&event)>0&&!viewer->touch_active&&
		!viewer->pointer_down&&!viewer->pointer_panning,
		"focus loss clears the remaining downgraded touch gesture");
	gui_image_viewer_destroy(viewer);
}

static void test_touch_swipe_navigation(void){
	image_viewer_test_backend*backend=&input_backend;
	gui_image_viewer*viewer=&input_viewer;
	struct window_event event;
	setup_viewer(viewer,backend);
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,300,160,BTN_TOUCH,1);
	event.input.slot=11;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.local_x=180,event.input.input_value=0;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.local_x=150;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->current==1,
		"a dominant left swipe in fit mode selects the next image");
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,150,160,BTN_TOUCH,1);
	event.input.slot=12;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.local_x=270,event.input.input_value=0;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.local_x=300;
	image_viewer_test_check(send_event(viewer,&event)>0&&viewer->current==0,
		"a dominant right swipe in fit mode selects the previous image");
	event=input_event(WINDOW_EVENT_TOUCH_DOWN,300,120,BTN_TOUCH,1);
	event.input.slot=13;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.local_x=200;
	event.input.local_y=280,event.input.input_value=0;
	send_event(viewer,&event);
	event.type=WINDOW_EVENT_TOUCH_UP;
	image_viewer_test_check(send_event(viewer,&event)==0&&viewer->current==0,
		"a mostly vertical gesture does not trigger horizontal navigation");
	gui_image_viewer_destroy(viewer);
}

void image_viewer_input_selftest(void){
	test_keyboard_routing();
	test_pointer_toolbar_and_wheel();
	test_open_dialog_keyboard();
	test_open_dialog_pointer_and_touch();
	test_content_double_tap();
	test_touch_slots_and_overflow();
	test_touch_pinch_and_release();
	test_touch_swipe_navigation();
}
