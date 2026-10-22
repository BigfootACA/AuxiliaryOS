/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../screen-test-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static window_fake window_mock;
static screen_test_ui ui;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int key(uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return screen_test_ui_event(&event,&ui);
}

/* The pixel at x, y of the window's buffer, as ARGB. */
static uint32_t pixel(int32_t x,int32_t y){
	uint32_t value;
	memcpy(&value,window_mock.pixels+(size_t)y*window_mock.info.stride+(size_t)x*4U,sizeof(value));
	return value&0xffffffU;
}

/* Each pattern drawn in turn, the keys stepping through them, and the end past the last. */
static void test_window(void){
	struct aux_lv_window_create options={
		.width=320,
		.height=240,
		.title="Screen Test",
		.fullscreen=true,
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	struct window_event tap={.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_UP};
	aux_lv_window*window;
	lv_obj_t*screen;
	bool drawn=true;
	window_fake_init(&window_mock,320,240);
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a full-screen screen test window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	screen_test_ui_init(&ui);
	screen_test_ui_build(screen,&ui);
	for(unsigned pattern=0;pattern<SCREEN_TEST_PATTERN_COUNT;pattern++){
		if(pattern&&key(KEY_RIGHT)!=AUX_LV_APP_EVENT_NONE)drawn=false;
		lv_obj_invalidate(screen);
		lv_refr_now(lv_obj_get_display(screen));
		if(ui.pattern!=pattern)drawn=false;
		if(pattern==SCREEN_TEST_RED&&pixel(5,5)!=0xff0000U)drawn=false;
		if(pattern==SCREEN_TEST_BLUE&&pixel(5,5)!=0x0000ffU)drawn=false;
		if(pattern==SCREEN_TEST_BARS&&(pixel(5,5)!=0xffffffU||pixel(315,5)!=0))drawn=false;
		if(pattern==SCREEN_TEST_GRADIENT&&!(pixel(2,100)<0x202020U&&pixel(317,100)>0xe0e0e0U))drawn=false;
	}
	check(drawn,"the right key steps through every pattern, each drawn as it should be");
	check(lv_obj_has_flag(ui.hint,LV_OBJ_FLAG_HIDDEN),"the hint goes after the first pattern");
	check(key(KEY_LEFT)==AUX_LV_APP_EVENT_NONE&&ui.pattern==SCREEN_TEST_GRID,"the left key goes back one");
	check(screen_test_ui_event(&tap,&ui)==AUX_LV_APP_EVENT_NONE&&ui.pattern==SCREEN_TEST_CHECKER&&
		screen_test_ui_event(&tap,&ui)==AUX_LV_APP_EVENT_QUIT,"a tap past the last pattern ends the test");
	check(key(KEY_ESC)==AUX_LV_APP_EVENT_QUIT,"escape ends the test");
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
}

int main(void){
	(void)gui_i18n_set_locale("en");
	test_window();
	if(failures){
		printf("screen-test selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("screen-test selftest: all checks passed");
	return 0;
}
