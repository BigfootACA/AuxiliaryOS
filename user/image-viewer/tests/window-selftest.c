/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<string.h>

/* Long enough for a changed accessibility tree to come due. */
#define WINDOW_TEST_SETTLE_MS 300

/* A two by one picture, one red and one blue pixel. */
static const uint8_t window_image[]="P6\n2 1\n255\n\xff\x00\x00\x00\x00\xff";
static window_fake window_mock;
static image_viewer_test_backend window_backend;

static bool window_press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0;
}

static int window_key(uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return viewer_event(&event,NULL);
}

static void window_touch(uint32_t type,uint32_t slot,int64_t x,int64_t y){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.input={.local_x=x,.local_y=y,.slot=slot},
	};
	(void)viewer_event(&event,NULL);
}

/* The LVGL window over two mock pictures: its named buttons, paging, zoom, and the open dialog. */
void image_viewer_window_selftest(void){
	static const char*const paths[]={"first.ppm","second.ppm"};
	static const char*const buttons[]={"Open","Rotate","Fit or actual size","Previous image","Zoom out","Zoom in","Next image"};
	struct aux_lv_window_create options={
		.width=640,
		.height=480,
		.title="Image Viewer",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	gui_image_viewer*viewer=viewer_model();
	aux_lv_window*window;
	lv_obj_t*screen;
	bool named=true;
	memset(&window_backend,0,sizeof(window_backend));
	window_backend.data=window_image,window_backend.length=sizeof(window_image)-1U;
	window_fake_init(&window_mock,640,480);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	image_viewer_test_check(
		viewer_ui_init(&image_viewer_test_backend_ops,&window_backend,0)==0&&
		gui_image_viewer_set_files(viewer,paths,2,0)==0&&gui_image_viewer_load_current(viewer)>=0&&
		viewer->image.width==2,
		"the viewer window opens its first picture over the mock backend"
	);
	image_viewer_test_check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	image_viewer_test_check(window!=NULL,"open a viewer window");
	if(!window){
		viewer_ui_destroy();
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	viewer_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	image_viewer_test_check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1,
		"the first frame publishes the window");
	for(size_t index=0;index<sizeof(buttons)/sizeof(buttons[0]);index++)
		if(!window_fake_accessibility_find(&window_mock,buttons[index],WINDOW_ACCESSIBILITY_ROLE_BUTTON))named=false;
	image_viewer_test_check(named,"each icon button is read by what it does");
	image_viewer_test_check(window_press(window,"Next image")&&viewer->current==1&&
		!strcmp(window_backend.path,"second.ppm"),"the next button loads the next picture");
	image_viewer_test_check(window_press(window,"Zoom in")&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM,
		"the zoom button leaves fit for a custom zoom");
	image_viewer_test_check(window_key(KEY_0)==AUX_LV_APP_EVENT_NONE&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT,
		"0 fits the picture again");
	if(window_press(window,"Zoom in")){
		uint32_t before=viewer->zoom_milli;
		/* The tiny picture is already at the largest zoom: pinch it smaller. */
		window_touch(WINDOW_EVENT_TOUCH_DOWN,0,200,200),window_touch(WINDOW_EVENT_TOUCH_DOWN,1,400,200);
		window_touch(WINDOW_EVENT_TOUCH_MOTION,1,300,200);
		image_viewer_test_check(viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM&&viewer->zoom_milli>before*3U/10U&&
			viewer->zoom_milli<before*7U/10U,"two fingers pinched to half as far apart zoom out about half");
		window_touch(WINDOW_EVENT_TOUCH_UP,1,300,200),window_touch(WINDOW_EVENT_TOUCH_UP,0,200,200);
		(void)window_key(KEY_0);
	}
	image_viewer_test_check(window_press(window,"Open")&&viewer->open_dialog&&
		window_fake_accessibility_find(&window_mock,"Cancel",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the open button asks for a path");
	image_viewer_test_check(window_press(window,"Cancel")&&!viewer->open_dialog,"the dialog cancels");
	image_viewer_test_check(window_key(KEY_Q)==AUX_LV_APP_EVENT_QUIT,"Q quits");
	viewer_ui_destroy();
	aux_lv_window_destroy(window);
	image_viewer_test_check(window_mock.closes==1,"the window closes once");
	window_fake_fini(&window_mock);
}
