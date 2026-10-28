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

static uint32_t pixel(unsigned x,unsigned y){
	uint32_t value;
	memcpy(&value,window_mock.pixels+y*window_mock.info.stride+x*4U,sizeof(value));
	return value;
}

static size_t objects(lv_obj_t*root){
	size_t count=1;
	for(uint32_t index=0;index<lv_obj_get_child_count(root);index++)
		count+=objects(lv_obj_get_child(root,index));
	return count;
}

static void render(aux_lv_window*window,lv_obj_t*screen){
	lv_refr_now(lv_obj_get_display(screen));
	check(aux_lv_window_present(window)==0,"the changed pixels present");
}

static uint64_t damage;

static int record_damage(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	int64_t width,height;
	(void)fake,(void)answer;
	if(!strcmp(method,"Damage")&&window_fake_arg_int(args,"width",&width)&&
		window_fake_arg_int(args,"height",&height)&&width>0&&height>0)damage+=(uint64_t)width*height;
	return WINDOW_FAKE_UNHANDLED;
}

static void test_trails(aux_lv_window*window,lv_obj_t*screen){
	lv_draw_buf_t*buffer=ui.trail;
	size_t count=objects(screen);
	lv_color32_t first,second;
	uint32_t background,marker;
	check(buffer&&buffer->header.w==800&&buffer->header.h==600,"the trail fits the window");
	if(!buffer)return;
	touch_test_ui_clear(&ui);
	touch(WINDOW_EVENT_TOUCH_UP,2,0,0);
	render(window,screen);
	background=pixel(626,460);
	touch(WINDOW_EVENT_TOUCH_DOWN,0,100,250),touch(WINDOW_EVENT_TOUCH_MOTION,0,200,250);
	touch(WINDOW_EVENT_TOUCH_UP,0,200,250);
	touch(WINDOW_EVENT_TOUCH_DOWN,3,100,350),touch(WINDOW_EVENT_TOUCH_MOTION,3,200,350);
	touch(WINDOW_EVENT_TOUCH_UP,3,200,350);
	first=lv_canvas_get_px(ui.area,150,250),second=lv_canvas_get_px(ui.area,150,350);
	check(first.alpha==255&&second.alpha==255&&memcmp(&first,&second,sizeof(first))&&
		!lv_canvas_get_px(ui.area,150,300).alpha,"contacts rasterize separate coloured strokes");
	for(unsigned index=0;index<TOUCH_TEST_POINTS+64U;index++)
		touch(index?WINDOW_EVENT_TOUCH_MOTION:WINDOW_EVENT_TOUCH_DOWN,1,600+(index&1U)*8U,450);
	render(window,screen);
	check(ui.trail==buffer&&objects(screen)==count&&ui.count==TOUCH_TEST_POINTS&&
		touch_test_ui_point(&ui,0)->contact==1&&lv_canvas_get_px(ui.area,150,250).alpha==255,
		"old strokes survive history eviction with fixed raster storage and object count");
	damage=0,window_mock.hook=record_damage;
	touch(WINDOW_EVENT_TOUCH_MOTION,1,616,450);
	render(window,screen);
	check(damage>0&&damage<800U*600U/2U,"one new segment damages only part of the window");
	window_mock.hook=NULL;
	marker=pixel(626,460);
	touch(WINDOW_EVENT_TOUCH_UP,1,616,450);
	render(window,screen);
	check(marker!=background&&pixel(626,460)==background,"lifting erases the marker without leaving a ghost");
	lv_obj_set_size(ui.area,640,480);
	lv_obj_update_layout(screen);
	check(ui.trail&&ui.trail->header.w==640&&ui.trail->header.h==480&&
		lv_canvas_get_px(ui.area,150,250).alpha==255,"shrinking preserves the visible strokes");
	lv_obj_set_size(ui.area,LV_PCT(100),LV_PCT(100));
	lv_obj_update_layout(screen);
	check(ui.trail&&ui.trail->header.w==800&&ui.trail->header.h==600&&
		lv_canvas_get_px(ui.area,150,350).alpha==255&&!lv_canvas_get_px(ui.area,700,500).alpha,
		"growing preserves strokes and clears newly exposed pixels");
	touch_test_ui_clear(&ui);
	render(window,screen);
	check(!lv_canvas_get_px(ui.area,150,250).alpha&&!lv_canvas_get_px(ui.area,150,350).alpha&&
		pixel(150,250)==background,"clear removes the rasterized strokes from the window");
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
	test_trails(window,screen);
	touch(WINDOW_EVENT_TOUCH_DOWN,0,300,300);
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
