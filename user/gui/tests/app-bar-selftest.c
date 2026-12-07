/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/wm-protocol.h>
#include<lvgl.h>
#include"window-fake.h"
#include<stdio.h>

static unsigned failures;
static unsigned action_count;
static window_fake fake;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void action_clicked(lv_event_t*event){
	(void)event;
	action_count++;
}

static void build_parent(lv_obj_t*screen,lv_obj_t**parent){
	*parent=lv_obj_create(screen);
	lv_obj_set_size(*parent,LV_PCT(100),LV_PCT(100));
	lv_obj_set_flex_flow(*parent,LV_FLEX_FLOW_COLUMN);
}

static void test_desktop(window_fake*fake){
	struct aux_lv_window_create options={
		.width=480,.height=640,.title="App bar desktop",.decorated=true,
		.ops=&window_fake_ops,.ops_opaque=fake,
	};
	aux_lv_window*window;
	lv_obj_t*parent,*bar,*action;

	fake->caps.form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"desktop app-bar fixture creates its window");
	if(!window)return;
	(void)aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_DARK);
	build_parent(aux_lv_window_screen(window),&parent);
	bar=aux_m3_app_bar(parent,NULL,"Desktop");
	action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	check(!lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&
		fake->info.border_width==WM_BORDER_WIDTH&&
		lv_obj_get_parent(action)==lv_obj_get_child(bar,-1),
		"desktop keeps the decorated window and visible app-bar actions");
	aux_lv_window_destroy(window);
}

static void test_handheld(window_fake*fake){
	struct aux_lv_window_create options={
		.width=480,.height=640,.title="App bar handheld",.decorated=true,
		.ops=&window_fake_ops,.ops_opaque=fake,
	};
	aux_lv_window*window;
	lv_obj_t*parent,*bar,*action,*navigation,*panel,*overflow=NULL;

	fake->caps.form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"handheld app-bar fixture creates its window");
	if(!window)return;
	(void)aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_DARK);
	build_parent(aux_lv_window_screen(window),&parent);
	bar=aux_m3_app_bar(parent,LV_SYMBOL_LEFT,"Handheld");
	navigation=aux_m3_app_bar_navigation(bar);
	(void)aux_m3_button(bar,AUX_M3_BUTTON_ICON,LV_SYMBOL_UP,NULL);
	action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	lv_obj_add_event_cb(action,action_clicked,LV_EVENT_CLICKED,NULL);
	panel=lv_obj_get_parent(navigation);
	check(lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&panel!=bar&&
		lv_obj_get_parent(lv_obj_get_parent(action))==panel&&
		lv_obj_has_flag(panel,LV_OBJ_FLAG_HIDDEN),
		"handheld hides the title bar and keeps actions in overflow");
	for(int32_t index=0;index<lv_obj_get_child_count(parent);index++){
		lv_obj_t*child=lv_obj_get_child(parent,index);
		if(lv_obj_check_type(child,&lv_button_class)&&child!=navigation&&child!=action){
			overflow=child;
			break;
		}
	}
	check(overflow!=NULL,"handheld app-bar overflow control is exposed");
	if(overflow){
		lv_obj_send_event(overflow,LV_EVENT_CLICKED,NULL);
		check(!lv_obj_has_flag(panel,LV_OBJ_FLAG_HIDDEN),
			"handheld overflow opens the preserved action tray");
		lv_obj_send_event(action,LV_EVENT_CLICKED,NULL);
		check(action_count==1,"handheld overflow action still dispatches its callback");
	}
	aux_lv_window_destroy(window);
}

int main(void){
	window_fake_init(&fake,1024,768);
	check(aux_lv_init()==0,"LVGL initializes for app-bar policy testing");
	if(!failures){
		test_desktop(&fake);
		window_fake_fini(&fake);
		window_fake_init(&fake,1024,768);
		test_handheld(&fake);
	}
	window_fake_fini(&fake);
	printf("gui-app-bar-selftest: %s\n",failures?"failed":"passed");
	return failures?1:0;
}
