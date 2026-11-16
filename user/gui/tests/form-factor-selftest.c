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
	check(gui_form_factor_select(SHELL_PREFS_MODE_AUTO,&handset)==
		GUI_FORM_FACTOR_TABLET,
		"Auto honors the output firmware's explicit Tablet form factor");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_TABLET);
	check(policy.touch_first&&policy.landscape&&policy.split&&policy.floating&&
		!policy.one_handed&&policy.decorations,
		"Tablet extends touch placement with landscape split and floating");
	gui_form_factor_policy_init(&policy,GUI_FORM_FACTOR_PHONE);
	check(policy.touch_first&&!policy.landscape&&policy.split&&policy.floating&&
		policy.one_handed,
		"Phone keeps its portrait and one-handed policy while sharing placement");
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

int main(void){
	test_selection();
	test_size_classes();
	test_caps();
	if(failures){
		printf("form-factor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("form-factor selftest: all checks passed");
	return 0;
}
