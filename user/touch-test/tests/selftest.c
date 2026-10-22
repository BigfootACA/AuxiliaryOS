/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../touch-test-private.h"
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
static touch_test_ui ui;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int touch(uint32_t type,uint32_t slot,int64_t x,int64_t y){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.input={.local_x=x,.local_y=y,.slot=slot},
	};
	return touch_test_ui_event(&event,&ui);
}

static int mouse(uint32_t type,int64_t x,int64_t y,int32_t value){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.input={.local_x=x,.local_y=y,.input_type=EV_KEY,.input_code=BTN_LEFT,.input_value=value},
	};
	return touch_test_ui_event(&event,&ui);
}

/* Two fingers, a mouse drag, overflow, and the trail kept once it is full. */
static void test_contacts(void){
	const touch_test_point*point;
	size_t count;
	check(touch_test_ui_init(&ui)==0,"the trail is allocated");
	touch(WINDOW_EVENT_TOUCH_DOWN,0,10,20),touch(WINDOW_EVENT_TOUCH_DOWN,3,100,200);
	touch(WINDOW_EVENT_TOUCH_MOTION,0,15,25),touch(WINDOW_EVENT_TOUCH_MOTION,3,110,210);
	check(touch_test_ui_down(&ui)==2&&ui.count==4&&(point=touch_test_ui_point(&ui,0))&&point->start&&
		point->contact==0&&(point=touch_test_ui_point(&ui,2))&&!point->start&&point->x==15,
		"each finger starts a stroke and its motion carries it on");
	touch(WINDOW_EVENT_TOUCH_UP,0,15,25),touch(WINDOW_EVENT_TOUCH_MOTION,0,50,50);
	check(touch_test_ui_down(&ui)==1&&ui.count==4,"a lifted finger leaves no trail as it moves");
	touch(WINDOW_EVENT_TOUCH_DOWN,TOUCH_TEST_SLOTS,1,1);
	check(ui.count==4,"a slot past the tracked ones is ignored");
	mouse(WINDOW_EVENT_POINTER_MOTION,5,5,0);
	mouse(WINDOW_EVENT_POINTER_BUTTON,5,5,1),mouse(WINDOW_EVENT_POINTER_MOTION,9,9,0);
	mouse(WINDOW_EVENT_POINTER_BUTTON,9,9,0),mouse(WINDOW_EVENT_POINTER_MOTION,30,30,0);
	check(ui.count==6&&touch_test_ui_point(&ui,4)->contact==TOUCH_TEST_MOUSE&&touch_test_ui_point(&ui,4)->start&&
		!ui.contacts[TOUCH_TEST_MOUSE].down,"the mouse draws only while its button is down");
	{
		struct window_event lost={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_TOUCH_MOTION,.flags=WINDOW_EVENT_OVERFLOW,
			.input={.slot=3},
		};
		(void)touch_test_ui_event(&lost,&ui);
	}
	check(!touch_test_ui_down(&ui),"lost events lift every contact");
	for(unsigned index=0;index<TOUCH_TEST_POINTS+10U;index++)
		touch(index?WINDOW_EVENT_TOUCH_MOTION:WINDOW_EVENT_TOUCH_DOWN,1,index,index);
	count=ui.count;
	check(count==TOUCH_TEST_POINTS&&touch_test_ui_point(&ui,count-1U)->x==(int32_t)(TOUCH_TEST_POINTS+9U),
		"a full trail drops its oldest points");
	touch(WINDOW_EVENT_TOUCH_UP,1,0,0);
	touch_test_ui_clear(&ui);
	check(!ui.count&&!touch_test_ui_down(&ui),"clear empties the trail");
}

static void test_window(void){
	struct aux_lv_window_create options={
		.width=800,
		.height=600,
		.title="Touch Test",
		.fullscreen=true,
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	const struct window_accessibility_node*clear=NULL;
	aux_lv_window*window;
	lv_obj_t*screen;
	window_fake_init(&window_mock,800,600);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a full-screen touch test window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	touch_test_ui_build(screen,&ui);
	touch(WINDOW_EVENT_TOUCH_DOWN,2,300,300),touch(WINDOW_EVENT_TOUCH_MOTION,2,340,320);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&strstr(lv_label_get_text(ui.status),"1 down")&&
		strstr(lv_label_get_text(ui.status),"340, 320"),"the bar says what is down and where");
	check(aux_lv_window_poll(window,300)==0&&
		(clear=window_fake_accessibility_find(&window_mock,"Clear",WINDOW_ACCESSIBILITY_ROLE_BUTTON))&&
		window_fake_accessibility_find(&window_mock,"Close",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"clear and close are read by name");
	if(clear){
		window_fake_accessibility_action(&window_mock,clear->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		check(aux_lv_window_dispatch_input(window)==0&&!ui.count,"the clear button empties the trail");
	}
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	touch_test_ui_destroy(&ui);
}

int main(void){
	(void)gui_i18n_set_locale("en");
	test_contacts();
	test_window();
	if(failures){
		printf("touch-test selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("touch-test selftest: all checks passed");
	return 0;
}
