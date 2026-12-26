/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/form-factor.h>
#include<gui/window-client.h>
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static gui_display_info display(
	uint32_t width,uint32_t height,uint32_t width_mm,uint32_t height_mm,
	bool touch,bool stylus
){
	return (gui_display_info){
		.width=width,
		.height=height,
		.width_mm=width_mm,
		.height_mm=height_mm,
		.dpi=160,
		.physical_size=width_mm&&height_mm,
		.touch=touch,
		.stylus=stylus,
		.posture=GUI_FOLD_UNKNOWN,
	};
}

static void test_selection(void){
	gui_display_info handset=display(1080,2400,68,151,true,false);
	gui_display_info tablet=display(2000,1200,214,128,true,false);
	gui_display_info pen_tablet=display(1600,1000,0,0,true,true);
	gui_display_info monitor=display(1920,1080,0,0,false,false);
	gui_display_info large_touch=display(1280,800,0,0,true,false);
	gui_form_factor_policy policy;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_PHONE,"a compact physical touch panel selects Phone");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_TABLET,"panel dimensions select Tablet without a board table");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&pen_tablet)==
		GUI_FORM_FACTOR_TABLET,"declared stylus capability selects Tablet");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&monitor)==
		GUI_FORM_FACTOR_DESKTOP,"a wide display without direct input selects Desktop");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&large_touch)==
		GUI_FORM_FACTOR_TABLET,"a wide direct-input display selects Tablet without EDID size");
	check(gui_form_factor_select(SHELL_PREFS_MODE_MOBILE,&tablet)==
		GUI_FORM_FACTOR_PHONE,"an explicit Phone choice overrides panel capabilities");
	check(gui_form_factor_select(SHELL_PREFS_MODE_TABLET,&handset)==
		GUI_FORM_FACTOR_TABLET,"an explicit Tablet choice overrides panel capabilities");
	check(gui_form_factor_select(SHELL_PREFS_MODE_DESKTOP,&tablet)==
		GUI_FORM_FACTOR_DESKTOP,"an explicit Desktop choice overrides panel capabilities");
	tablet.firmware_form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_DESKTOP,
		"Auto honors the output firmware's explicit Desktop form factor");
	tablet.firmware_form_factor=WINDOW_FORM_FACTOR_HANDHELD;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_PHONE,
		"Auto honors the output firmware's explicit handheld form factor");
	tablet.firmware_form_factor=WINDOW_FORM_FACTOR_TABLET;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_TABLET,
		"Auto honors the output firmware's explicit Tablet form factor");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_TABLET);
	check(policy.touch_first&&policy.landscape&&policy.split&&policy.floating&&
		!policy.one_handed&&!policy.decorations,
		"Tablet extends touch placement with landscape split and floating, unframed");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_DESKTOP);
	check(policy.decorations&&!policy.touch_first,"Desktop frames its windows");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_PHONE);
	check(policy.touch_first&&!policy.landscape&&policy.split&&policy.floating&&
		policy.one_handed&&!policy.decorations,
		"Phone keeps its portrait and one-handed policy while sharing placement");
	check(gui_form_factor_select(SHELL_PREFS_MODE_TV,&tablet)==GUI_FORM_FACTOR_TV,
		"a TV choice overrides panel capabilities");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&monitor)!=GUI_FORM_FACTOR_TV,
		"a large display alone does not select TV");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_TV);
	check(!policy.touch_first&&policy.landscape&&!policy.split&&!policy.floating&&
		!policy.decorations&&!policy.one_handed,
		"TV runs one unframed task without assuming touch");
}

static void test_size_classes(void){
	gui_layout_metrics metrics;
	check(gui_layout_measure(599,479,160,&metrics)==0&&
		metrics.width_dp==599&&metrics.height_dp==479&&
		metrics.width_class==GUI_SIZE_CLASS_COMPACT&&
		metrics.height_class==GUI_SIZE_CLASS_COMPACT,
		"layout classes use compact below both framework boundaries");
	check(gui_layout_measure(600,480,160,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_MEDIUM&&
		metrics.height_class==GUI_SIZE_CLASS_MEDIUM,
		"layout classes include their medium lower boundaries");
	check(gui_layout_measure(840,900,160,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_EXPANDED&&
		metrics.height_class==GUI_SIZE_CLASS_EXPANDED,
		"layout classes include their expanded lower boundaries");
	check(gui_layout_measure(1140,720,200,&metrics)==0&&
		metrics.width_dp==912&&metrics.height_dp==576&&
		metrics.width_class==GUI_SIZE_CLASS_EXPANDED,
		"large physical pixels convert through logical density");
	check(gui_layout_measure(560,900,200,&metrics)==0&&
		metrics.width_dp==448&&metrics.height_dp==720&&
		metrics.width_class==GUI_SIZE_CLASS_COMPACT,
		"a narrow pane on a large panel remains compact");
}

static void test_caps(void){
	gui_window_caps caps={
		.features=WINDOW_FEATURE_PHYSICAL_SIZE|WINDOW_FEATURE_TOUCH_INPUT|
			WINDOW_FEATURE_STYLUS_INPUT,
		.width=2000,
		.height=1200,
		.width_mm=214,
		.height_mm=128,
		.dpi_x=240,
		.dpi_y=240,
	};
	gui_display_info info;
	check(gui_form_factor_display_info(&info,&caps)==0&&info.physical_size&&
		info.touch&&info.stylus&&info.width_mm==214,
		"window capabilities feed display form-factor selection");
	caps.form_factor=WINDOW_FORM_FACTOR_TABLET;
	check(gui_form_factor_display_info(&info,&caps)==0&&
		info.firmware_form_factor==WINDOW_FORM_FACTOR_TABLET,
		"window capabilities preserve the firmware form-factor policy");
}

static gui_fold_posture sample(bool available,int angle,const char*posture){
	uint64_t buf[64];
	ipcbus_writer w;
	const void*data;
	size_t size;
	gui_fold_posture result=GUI_FOLD_UNKNOWN;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"available");
	ipcbus_write_bool(&w,available);
	ipcbus_write_key(&w,"angle");
	ipcbus_write_int(&w,angle);
	ipcbus_write_key(&w,"posture");
	ipcbus_write_string(&w,posture);
	ipcbus_write_map_end(&w);
	if(ipcbus_writer_finish(&w,&data,&size)==0)
		result=gui_fold_posture_read(ipcbus_view_root(data,size,NULL));
	ipcbus_writer_fini(&w);
	return result;
}

static void test_fold(void){
	gui_display_info fold=display(800,1200,80,120,true,false);
	gui_display_info other=fold;
	gui_rect work={.x=8,.y=30,.width=760,.height=980},regions[2];
	fold.posture=sample(true,180,"flat");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&fold)==GUI_FORM_FACTOR_TABLET,
		"the open hinge selects Tablet even on a narrow panel");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&other)==GUI_FORM_FACTOR_PHONE,
		"another output keeps its own policy");
	check(gui_form_factor_select(SHELL_PREFS_MODE_MOBILE,&fold)==GUI_FORM_FACTOR_PHONE,
		"manual Phone wins over the open hinge");
	fold.width=2000;
	fold.posture=sample(true,0,"folded");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&fold)==GUI_FORM_FACTOR_PHONE,
		"a folded hinge selects Phone on a wide panel");
	fold.width=800;
	fold.posture=sample(true,90,"tabletop");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&fold)==GUI_FORM_FACTOR_TABLET,
		"half-fold uses Tablet placement");
	fold.posture=sample(false,90,"tabletop");
	check(gui_fold_selection(GUI_FOLD_CLOSED,sample(true,20,"book"))==GUI_FOLD_CLOSED&&
		gui_fold_selection(GUI_FOLD_FLAT,sample(true,165,"book"))==GUI_FOLD_FLAT&&
		gui_fold_selection(GUI_FOLD_TABLETOP,sample(true,157,"book"))==GUI_FOLD_TABLETOP&&
		gui_fold_selection(GUI_FOLD_FLAT,sample(true,29,"book"))==GUI_FOLD_FLAT&&
		gui_fold_selection(GUI_FOLD_CLOSED,fold.posture)==GUI_FOLD_UNKNOWN,
		"intermediate angles retain the stable mode and sensor loss clears it");
	check(fold.posture==GUI_FOLD_UNKNOWN&&sample(true,181,"flat")==GUI_FOLD_UNKNOWN&&
		sample(true,90,"other")==GUI_FOLD_UNKNOWN,
		"unavailable, invalid angle or unrecognized posture cannot select a fold layout");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&fold)==GUI_FORM_FACTOR_PHONE,
		"sensor loss falls back to display capabilities");
	check(gui_tabletop_regions(&work,1201,7,regions)&&
		regions[0].x==8&&regions[0].y==30&&regions[0].width==760&&regions[0].height==567&&
		regions[1].x==8&&regions[1].y==604&&regions[1].width==760&&regions[1].height==406,
		"asymmetric workarea clips panes without shifting the physical hinge");
	work.height=100;
	check(!gui_tabletop_regions(&work,1201,7,regions),
		"one side hidden by the workarea cannot form two panes");
	work.height=UINT32_MAX;
	check(!gui_tabletop_regions(&work,1201,7,regions),
		"workarea overflow does not manufacture a pane");
}

static void test_keyboard_dock(void){
	gui_display_info handset=display(1080,2400,68,151,true,false);
	gui_display_info tablet=display(2000,1200,214,128,true,false);
	gui_window_caps caps={.features=WINDOW_FEATURE_KEYBOARD_DOCK};
	gui_display_info info;
	handset.keyboard_dock=tablet.keyboard_dock=true;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_DESKTOP,"a docked tablet selects Desktop");
	check(gui_form_factor_select(SHELL_PREFS_MODE_TABLET,&tablet)==
		GUI_FORM_FACTOR_TABLET,"an explicit Tablet choice survives the dock");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_PHONE,"a docked phone keeps its own layout");
	handset=display(2400,1080,151,68,true,false);
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_PHONE,"a phone held sideways is still a phone");
	handset.keyboard_dock=true;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_PHONE,"a docked phone held sideways keeps its own layout");
	check(gui_form_factor_display_info(&info,&caps)==0&&info.keyboard_dock,
		"window capabilities report the keyboard dock");
}

static void test_keyboard_and_mouse(void){
	gui_display_info handset=display(1080,2400,68,151,true,false);
	gui_display_info tablet=display(2000,1200,214,128,true,false);
	gui_window_caps caps={.features=WINDOW_FEATURE_KEYBOARD_INPUT};
	gui_display_info info;
	tablet.keyboard=true;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_TABLET,"a keyboard alone leaves a tablet a tablet");
	tablet.keyboard=false,tablet.pointer=true;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_TABLET,"a mouse alone leaves a tablet a tablet");
	tablet.keyboard=handset.keyboard=handset.pointer=true;
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&tablet)==
		GUI_FORM_FACTOR_DESKTOP,"a tablet with a keyboard and a mouse selects Desktop");
	check(gui_form_factor_select(SHELL_PREFS_MODE_TABLET,&tablet)==
		GUI_FORM_FACTOR_TABLET,"an explicit Tablet choice survives the keyboard and the mouse");
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_PHONE,"a phone with a keyboard and a mouse keeps its own layout");
	check(gui_form_factor_display_info(&info,&caps)==0&&info.keyboard&&!info.pointer&&
		!info.keyboard_dock,"window capabilities report the keyboard");
	caps.features=WINDOW_FEATURE_POINTER_INPUT;
	check(gui_form_factor_display_info(&info,&caps)==0&&info.pointer&&!info.keyboard,
		"window capabilities report the mouse");
}

int main(void){
	test_fold();
	test_selection();
	test_size_classes();
	test_caps();
	test_keyboard_dock();
	test_keyboard_and_mouse();
	if(failures){
		printf("form-factor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("form-factor selftest: all checks passed");
	return 0;
}
