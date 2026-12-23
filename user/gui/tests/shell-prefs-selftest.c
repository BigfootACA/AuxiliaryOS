/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/shell-prefs.h>
#include<gui/lvgl-window.h>
#include<gui/tv-shell.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<lvgl.h>
#include"window-fake.h"

/* Keep this test on the production mobile build and refresh paths. */
#include"../../desktop-shell/lvgl-main.c"

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int write_text(const char*path,const char*text){
	FILE*file=fopen(path,"w");
	int saved;
	if(!file)return -1;
	if(fputs(text,file)<0){
		saved=errno;
		(void)fclose(file);
		errno=saved;
		return -1;
	}
	if(fclose(file)<0)return -1;
	return 0;
}

static void test_defaults_and_round_trip(const char*path){
	shell_prefs first,second;
	shell_prefs_init(&first);
	check(first.mode==SHELL_PREFS_MODE_AUTO&&first.theme==SHELL_PREFS_THEME_DARK&&
		first.nav==SHELL_PREFS_NAV_BUTTONS&&first.dpi==SHELL_PREFS_DPI_AUTO&&
		first.gesture_sensitivity==1&&first.gesture_edge_width_dp==24&&
		first.gesture_handle_visible&& !first.gesture_immersive&&
		!first.rotation_locked&&!first.show_fps,
		"defaults are stable");
	check(shell_prefs_resolve_dpi(SHELL_PREFS_DPI_AUTO,0)==SHELL_PREFS_DPI_DEFAULT&&
		shell_prefs_resolve_dpi(SHELL_PREFS_DPI_AUTO,340)==340&&
		shell_prefs_resolve_dpi(SHELL_PREFS_DPI_AUTO,600)==SHELL_PREFS_DPI_MAX&&
		shell_prefs_resolve_dpi(SHELL_PREFS_DPI_AUTO,40)==SHELL_PREFS_DPI_MIN&&
		shell_prefs_resolve_dpi(200,340)==200,
		"configured dpi wins, otherwise the output density is clamped");
	check(shell_prefs_px(34)==34&&shell_prefs_ui_dpi()==SHELL_PREFS_DPI_DEFAULT,
		"chrome keeps base sizes until a density is set");
	check(shell_prefs_form_factor_from_output(1280,720,160,90)==
		SHELL_FORM_FACTOR_HANDHELD&&
		shell_prefs_form_factor_from_output(1920,1080,530,300)==
		SHELL_FORM_FACTOR_DESKTOP&&
		shell_prefs_form_factor_from_output(1024,768,0,0)==
		SHELL_FORM_FACTOR_UNKNOWN,
		"form-factor policy uses firmware physical size and never guesses when absent");
	check(shell_prefs_output_is_mobile(SHELL_FORM_FACTOR_UNKNOWN,1280,720,160,90,
		SHELL_PREFS_MODE_AUTO)&&
		!shell_prefs_output_is_mobile(SHELL_FORM_FACTOR_DESKTOP,1920,1080,530,300,
		SHELL_PREFS_MODE_AUTO),
		"mobile layout resolves unknown outputs before applying automatic mode");
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT*2U);
	check(shell_prefs_px(34)==68&&shell_prefs_px(2)==4,"chrome scales with the ui dpi");
	shell_prefs_set_ui_dpi(0);
	first.mode=SHELL_PREFS_MODE_HANDHELD;
	first.theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
	first.nav=SHELL_PREFS_NAV_GESTURES;
	first.gesture_sensitivity=2;
	first.gesture_edge_width_dp=36;
	first.gesture_handle_visible=false;
	first.gesture_immersive=true;
	first.wallpaper=SHELL_PREFS_WALLPAPER_MIST;
	first.dpi=240;
	first.cutout_x=-4,first.cutout_y=8,first.cutout_w=80,first.cutout_h=32;
	first.lock_enabled=true,first.idle_lock_sec=120,first.rotation_locked=true;
	strcpy(first.language,"en-US");
	first.brightness=65;
	first.pointer_speed=140;
	first.show_fps=true;
	strcpy(first.lock_pin_hash,"stored");
	check(shell_prefs_save(&first,path)==0,"preferences save succeeds");
	shell_prefs_init(&second);
	check(shell_prefs_load(&second,path)==0&&
		!memcmp(&first,&second,sizeof(first)),"preferences round-trip preserves state");
	check(!shell_prefs_gesture_handle_shown(&first,true)&&
		!shell_prefs_gesture_handle_shown(&first,false),
		"a disabled gesture bar stays hidden after every shell refresh");
	first.gesture_handle_visible=true;
	check(shell_prefs_gesture_handle_shown(&first,true)&&
		!shell_prefs_gesture_handle_shown(&first,false),
		"the gesture bar requires both the preference and manager visibility");
	check(shell_prefs_parse_mode("handheld",&second.mode)==0&&
		second.mode==SHELL_PREFS_MODE_HANDHELD&&
		!strcmp(shell_prefs_mode_name(second.mode),"handheld")&&
		shell_prefs_mode_is_mobile(second.mode,1920,1080),
		"handheld mode selects the landscape mobile shell");
	check(shell_prefs_parse_mode("car",&second.mode)==0&&
		second.mode==SHELL_PREFS_MODE_CAR&&
		!strcmp(shell_prefs_mode_name(second.mode),"car")&&
		shell_prefs_mode_is_car(second.mode)&&
		shell_prefs_mode_is_mobile(second.mode,1920,1080),
		"car mode is explicit, persisted by name, and uses the mobile input surface");
	errno=0;
	check(shell_prefs_parse_mode("carriage",&second.mode)<0&&errno==EINVAL,
		"nearby mode names are rejected");
}

static void test_tv(void){
	const uint32_t sink=WINDOW_FEATURE_EXTERNAL_OUTPUT|WINDOW_FEATURE_TV_SINK;
	const gui_rect output={.width=1920,.height=1080},small={.width=80,.height=80};
	shell_prefs prefs;
	gui_rect rect;
	shell_prefs_init(&prefs);
	check(shell_prefs_parse_mode("tv",&prefs.mode)==0&&prefs.mode==SHELL_PREFS_MODE_TV&&
		!strcmp(shell_prefs_mode_name(prefs.mode),"tv")&&
		shell_prefs_mode_is_mobile(prefs.mode,1920,1080),
		"TV mode is persisted by name and runs one task");
	check(gui_tv_resolve_mode(SHELL_PREFS_MODE_AUTO,sink,WINDOW_FORM_FACTOR_UNKNOWN)==
		SHELL_PREFS_MODE_TV,"a declared external television selects TV");
	check(gui_tv_resolve_mode(SHELL_PREFS_MODE_AUTO,WINDOW_FEATURE_EXTERNAL_OUTPUT,0)==
		SHELL_PREFS_MODE_AUTO&&
		gui_tv_resolve_mode(SHELL_PREFS_MODE_AUTO,WINDOW_FEATURE_TV_SINK,0)==
		SHELL_PREFS_MODE_AUTO,"a monitor or an internal panel stays automatic");
	check(gui_tv_resolve_mode(SHELL_PREFS_MODE_AUTO,sink,WINDOW_FORM_FACTOR_HANDHELD)==
		SHELL_PREFS_MODE_AUTO&&
		gui_tv_resolve_mode(SHELL_PREFS_MODE_DESKTOP,sink,0)==SHELL_PREFS_MODE_DESKTOP,
		"a handheld and an explicit choice are kept");
	check(gui_tv_resolve_dpi(SHELL_PREFS_MODE_TV,0,0,SHELL_PREFS_DPI_AUTO,100)==150&&
		gui_tv_resolve_dpi(SHELL_PREFS_MODE_TV,0,0,100,200)==100&&
		gui_tv_resolve_dpi(SHELL_PREFS_MODE_AUTO,0,0,SHELL_PREFS_DPI_AUTO,100)==100,
		"only an automatic TV density is scaled");
	prefs.overscan_left=50;
	prefs.overscan_top=25;
	check(gui_tv_workspace_rect(&output,&prefs,SHELL_PREFS_DPI_DEFAULT,&rect)==0&&
		rect.x==128&&rect.y==59&&rect.width==1760&&rect.height==989,
		"the TV workspace is inside the overscan and the content inset");
	errno=0;
	check(gui_tv_workspace_rect(&small,&prefs,SHELL_PREFS_DPI_DEFAULT,&rect)<0&&
		errno==ENOSPC,"an inset that would hide the output is refused");
}

static void test_gesture_bar_show_paths(void){
	static window_fake fake;
	shell_state state={0};
	aux_lv_window*window;
	lv_obj_t*screen,*indicator;
	struct aux_lv_window_create options={
		.width=1080,.height=2400,.title="shell-prefs-gesture-bar",
		.ops=&window_fake_ops,.ops_opaque=&fake,
	};
	window_fake_fini(&fake);
	window_fake_init(&fake,1080,2400);
	check(aux_lv_init()==0,"shell gesture-bar test initializes LVGL");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"shell gesture-bar test creates a fake shell window");
	if(!window)return;
	state.window=window;
	state.width=1080;
	state.height=2400;
	state.form_factor=WINDOW_FORM_FACTOR_TABLET;
	state.ui_mode=SHELL_MODE_MOBILE;
	state.mobile_view=SHELL_MOBILE_HOME;
	shell_prefs_init(&state.prefs);
	state.prefs.dpi=SHELL_PREFS_DPI_DEFAULT;
	state.prefs.nav=SHELL_PREFS_NAV_GESTURES;
	state.prefs.gesture_handle_visible=false;
	state.navigation_handle_visible=true;
	shell_apply_theme(&state);
	screen=aux_lv_window_screen(window);
	shell_build_mobile_ui(&state,screen);
	indicator=state.mobile_nav?lv_obj_get_child(state.mobile_nav,0):NULL;
	check(indicator&&lv_obj_get_width(indicator)==
		(int32_t)shell_prefs_scale(120,state.prefs.dpi)&&
		lv_obj_has_flag(indicator,LV_OBJ_FLAG_HIDDEN),
		"mobile build keeps a disabled gesture bar object hidden");
	shell_refresh_mobile_workspace(&state);
	indicator=state.mobile_nav?lv_obj_get_child(state.mobile_nav,0):NULL;
	check(indicator&&lv_obj_get_width(indicator)==
		(int32_t)shell_prefs_scale(120,state.prefs.dpi)&&
		lv_obj_has_flag(indicator,LV_OBJ_FLAG_HIDDEN),
		"mobile workspace refresh keeps a disabled gesture bar hidden");
	aux_lv_window_destroy(window);
}

/* The view and the way back stay with what is on screen: only a rebuild may start at home. */
static void test_output_notice_view(shell_mobile_view view){
	const ipcbus_message notice={.type=IPCBUS_MSG_EVENT};
	gui_window_caps caps={.width=1080,.height=2400,.form_factor=WINDOW_FORM_FACTOR_TABLET};
	shell_state state={0};
	shell_prefs_init(&state.prefs);
	check(shell_apply_output_caps(&state,&caps)>0&&state.ui_mode==SHELL_MODE_MOBILE,
		"the first output of a phone selects the mobile shell");
	state.mobile_view=view;
	state.mobile_app_bars_due_ms=1234;
	check(desktop_shell_mobile_history_push(&state.mobile_history,SHELL_MOBILE_HOME)==0,
		"the view has a way back");
	/* A keyboard or a touch device that comes or goes announces the same output again. */
	for(unsigned count=0;count<2;count++){
		state.output_caps_due=false;
		shell_output_caps_event(-1,-1,&notice,&state);
		check(state.output_caps_due&&shell_apply_output_caps(&state,&caps)==0,
			"an input device leaves the output as it was");
		check(state.mobile_view==view&&state.mobile_history.count==1&&
			state.mobile_app_bars_due_ms==1234,
			"an output that did not change keeps the view and the way back");
	}
	caps.features=WINDOW_FEATURE_EXTERNAL_OUTPUT|WINDOW_FEATURE_TV_SINK;
	check(shell_apply_output_caps(&state,&caps)>0&&state.tv&&
		state.mobile_view==view&&state.mobile_history.count==1,
		"a television rebuilds the mobile shell in the same view");
	caps.features=0;
	caps.width=2400,caps.height=1080;
	check(shell_apply_output_caps(&state,&caps)>0&&state.ui_mode==SHELL_MODE_DESKTOP,
		"unfolding to a wide output rebuilds the shell as a desktop");
	caps.width=1080,caps.height=2400;
	check(shell_apply_output_caps(&state,&caps)>0&&state.ui_mode==SHELL_MODE_MOBILE&&
		state.mobile_view==SHELL_MOBILE_HOME&&!state.mobile_history.count&&
		!state.mobile_app_bars_due_ms,
		"folding back to a phone starts at home");
	desktop_shell_mobile_history_destroy(&state.mobile_history);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

/* What is on screen is the view the shell takes itself to be in. */
static void check_output_view(const shell_state*state,shell_mobile_view view,bool shade,const char*when){
	bool tasks=state->mobile_task_grid||state->mobile_task_empty;
	bool panel=state->mobile_shade&&!lv_obj_has_flag(state->mobile_shade,LV_OBJ_FLAG_HIDDEN);
	if(state->mobile_view==view&&state->mobile_history.count==1&&tasks==(view==SHELL_MOBILE_TASKS)&&
		(view!=SHELL_MOBILE_APP||state->mobile_app_bars_due_ms==1234)&&
		state->shade_open==shade&&panel==shade)return;
	failures++;
	printf("FAIL: view %u %s (view=%u, history=%zu, tasks=%d, due=%llu, shade=%d, panel=%d)\n",
		(unsigned)view,when,(unsigned)state->mobile_view,state->mobile_history.count,tasks,
		(unsigned long long)state->mobile_app_bars_due_ms,state->shade_open,panel);
}

/* A new density rebuilds the shell in its view, also when the window cannot be presented at first. */
static void test_output_rebuild_view(shell_mobile_view view,bool shade){
	static window_fake fake;
	static shell_state state;
	struct aux_lv_window_create options={
		.width=1080,.height=2400,.title="shell-prefs-output",
		.ops=&window_fake_ops,.ops_opaque=&fake,
	};
	memset(&state,0,sizeof(state));
	window_fake_fini(&fake);
	window_fake_init(&fake,1080,2400);
	fake.caps.form_factor=WINDOW_FORM_FACTOR_TABLET;
	fake.caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
	fake.caps.dpi_x=fake.caps.dpi_y=160;
	check(gui_window_output_set_transport(&window_fake_ops,&fake)==0,"the output answers the test");
	shell_prefs_init(&state.prefs);
	state.dpi_auto=true;
	state.window=aux_lv_window_create(&options);
	check(state.window!=NULL,"the output test creates a fake shell window");
	if(!state.window)goto out;
	check(shell_refresh_output_caps(&state)==0&&state.ui_mode==SHELL_MODE_MOBILE&&!state.output_rebuild_due,
		"the first output of a phone builds the mobile shell");
	state.mobile_view=view;
	state.mobile_app_bars_due_ms=view==SHELL_MOBILE_APP?1234:0;
	check(desktop_shell_mobile_history_push(&state.mobile_history,SHELL_MOBILE_HOME)==0,
		"the view has a way back");
	shell_refresh_mobile_workspace(&state);
	if(shade)shell_set_shade_open(&state,true);
	check_output_view(&state,view,shade,"before the output changes");
	fake.caps.dpi_x=fake.caps.dpi_y=240;
	check(shell_refresh_output_caps(&state)==0&&!state.output_rebuild_due,"a new density rebuilds the shell");
	check_output_view(&state,view,shade,"after a rebuild");
	fake.caps.dpi_x=fake.caps.dpi_y=320;
	fake.fail_method="Present",fake.fail_errno=EIO,fake.fail_count=1;
	errno=0;
	check(shell_refresh_output_caps(&state)<0&&errno==EIO&&state.output_rebuild_due,
		"a rebuild that cannot be presented is due again");
	check_output_view(&state,view,shade,"after a failed rebuild");
	check(shell_refresh_output_caps(&state)==0&&!state.output_rebuild_due,"the next try rebuilds the shell");
	check_output_view(&state,view,shade,"after the next try");
	aux_lv_window_destroy(state.window);
out:
	(void)gui_window_output_set_transport(NULL,NULL);
	desktop_shell_mobile_history_destroy(&state.mobile_history);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

static void test_parser_errors(const char*path){
	shell_prefs prefs;
	shell_prefs_wallpaper wallpaper;
	char longline[640];
	check(shell_prefs_parse_wallpaper("live",&wallpaper)==0&&
		wallpaper==SHELL_PREFS_WALLPAPER_LIVE&&
		shell_prefs_parse_wallpaper("moving",&wallpaper)<0&&errno==EINVAL,
		"the live wallpaper name parses and unknown names are rejected");
	check(write_text(path,"version=2\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"wrong version is rejected");
	check(write_text(path,"version=1\nmode=desktop\nmode=mobile\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EEXIST),"duplicate fields are rejected");
	check(write_text(path,"version=1\nlock_enabled=maybe\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"invalid booleans are rejected");
	check(write_text(path,"version=1\nrotation_locked=maybe\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),
		"an invalid rotation lock boolean is rejected");
	check(write_text(path,"version=1\nshow_fps=maybe\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),
		"an invalid show_fps boolean is rejected");
	check(write_text(path,"version=1\nbrightness=200\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"out-of-range brightness is rejected");
	check(write_text(path,"version=1\npointer_speed=5\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"out-of-range pointer speed is rejected");
	check(write_text(path,"version=1\ngesture_edge_width_dp=11\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),
		"an edge width below the gesture policy is rejected");
	check(write_text(path,"version=1\nunknown=value\nmode=mobile\r\n")<0||
		(shell_prefs_load(&prefs,path)==0&&prefs.mode==SHELL_PREFS_MODE_MOBILE&&
		 !prefs.rotation_locked),
		"unknown fields, CRLF and a missing rotation lock keep defaults");
	check(shell_prefs_parse_mode("gamepad",&prefs.mode)<0&&errno==EINVAL,
		"unknown shell modes are rejected");
	memset(longline,'x',sizeof(longline)-2);
	longline[0]='v',longline[1]='e',longline[2]='r',longline[3]='s';
	longline[4]='i',longline[5]='o',longline[6]='n',longline[7]='=';
	longline[sizeof(longline)-2]='\n',longline[sizeof(longline)-1]=0;
	check(write_text(path,longline)<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EOVERFLOW),"long lines are rejected");
}

/* A punch-hole at the top of a 1080x2400 panel, shown at each rotation. */
static void test_rotated_cutout(void){
	shell_prefs prefs;
	uint32_t base_status,base_nav,status,nav;
	shell_prefs_init(&prefs);
	shell_prefs_safe_area(&prefs,1080,2400,0,&base_status,&base_nav);
	prefs.cutout_x=100,prefs.cutout_y=20,prefs.cutout_w=80,prefs.cutout_h=200;
	shell_prefs_safe_area(&prefs,1080,2400,0,&status,&nav);
	check(status>=220&&nav==base_nav&&shell_prefs_cutout_left(&prefs,1080,2400,0),
		"unrotated, the cutout pushes the status bar down and sits left");
	shell_prefs_safe_area(&prefs,1080,2400,180,&status,&nav);
	check(status==base_status&&nav>=220&&!shell_prefs_cutout_left(&prefs,1080,2400,180),
		"upside down, the cutout moves to the bottom and lifts the navigation");
	prefs.cutout_x=500;
	shell_prefs_safe_area(&prefs,2400,1080,90,&status,&nav);
	check(status==base_status&&nav==base_nav&&!shell_prefs_cutout_left(&prefs,2400,1080,90),
		"turned to landscape, a centred cutout lands mid side and leaves both bars alone");
	shell_prefs_safe_area(&prefs,2400,1080,270,&status,&nav);
	check(status==base_status&&nav==base_nav,"the other landscape side leaves them alone too");
	}

static void test_eink_mode(void){
	shell_prefs_mode mode=SHELL_PREFS_MODE_AUTO;
	check(shell_prefs_parse_mode("eink",&mode)==0&&
		!strcmp(shell_prefs_mode_name(mode),"eink"),
		"E-ink is a selectable display mode");
	check(shell_prefs_parse_mode("invalid",&mode)<0&&errno==EINVAL,
		"unknown display modes are rejected");
}

static void test_watch_mode(void){
	shell_prefs prefs;
	shell_prefs_mode mode=SHELL_PREFS_MODE_AUTO;
	uint32_t status=1,nav=1;
	check(shell_prefs_parse_mode("watch",&mode)==0&&mode==SHELL_PREFS_MODE_WATCH&&
		!strcmp(shell_prefs_mode_name(mode),"watch")&&
		shell_prefs_mode_is_mobile(mode,1000,1000),
		"Watch mode parses, persists, and selects a compact layout");
	shell_prefs_init(&prefs);
	prefs.mode=SHELL_PREFS_MODE_WATCH;
	shell_prefs_safe_area(&prefs,1000,1000,0,&status,&nav);
	check(status==0&&nav==0,"Watch mode hides the status and navigation bars");
}

static void relaunch_told(shell_state*state,int64_t pid,int64_t start,const char*package){
	ipcbus_writer event;
	ipcbus_message message={.type=IPCBUS_MSG_EVENT};
	const void*data;
	size_t length;
	ipcbus_writer_init(&event,NULL,0);
	ipcbus_write_map_begin(&event);
	ipcbus_write_key(&event,"pid");ipcbus_write_int(&event,pid);
	if(start){ipcbus_write_key(&event,"start_ns");ipcbus_write_int(&event,start);}
	if(package){ipcbus_write_key(&event,"package");ipcbus_write_string(&event,package);}
	ipcbus_write_map_end(&event);
	check(ipcbus_writer_finish(&event,&data,&length)==0,"a relaunch event is written");
	message.value=ipcbus_view_root(data,length,NULL);
	shell_relaunch_event(-1,-1,&message,state);
	ipcbus_writer_fini(&event);
}

static void test_relaunched_identity(void){
	static shell_state state;
	const struct wm_window_info windows[]={
		{.id=1,.owner_pid=40,.title="Other",.application="org.example.other"},
		{.id=2,.owner_pid=41,.title="Notes",.application="org.example.notes"},
		{.id=3,.owner_pid=40,.title="Notes",.application="org.example.notes"},
		{.id=4,.owner_pid=42,.title="Old"},
	};
	const struct wm_window_info*window=shell_relaunched_window(windows,4,40,"org.example.notes");
	check(window&&window->id==3,"the window of a relaunched app has its process and package");
	check(!shell_relaunched_window(windows,4,41,"org.example.other")&&
		!shell_relaunched_window(windows,4,42,"org.example.notes"),
		"a process of another package is not taken for the relaunched app");
	relaunch_told(&state,40,0,"org.example.notes");
	relaunch_told(&state,40,7,NULL);
	check(!state.relaunch_pid,"an event without the start of the process or its package is dropped");
	relaunch_told(&state,40,7,"org.example.notes");
	check(state.relaunch_pid==40&&state.relaunch_start==7&&
		!strcmp(state.relaunch_package,"org.example.notes"),"the whole identity is kept until the raise");
}

int main(void){
	char path[]="shell-prefs-selftest-XXXXXX";
	int fd=mkstemp(path);
	if(fd<0){
		printf("shell prefs selftest: setup failed: %s\n",strerror(errno));
		return 1;
	}
	(void)close(fd);
	test_defaults_and_round_trip(path);
	test_tv();
	test_gesture_bar_show_paths();
	test_output_notice_view(SHELL_MOBILE_APP);
	test_output_notice_view(SHELL_MOBILE_TASKS);
	test_output_rebuild_view(SHELL_MOBILE_HOME,true);
	test_output_rebuild_view(SHELL_MOBILE_APP,false);
	test_output_rebuild_view(SHELL_MOBILE_TASKS,false);
	test_parser_errors(path);
	test_rotated_cutout();
	test_eink_mode();
	test_watch_mode();
	test_relaunched_identity();
	(void)unlink(path);
	if(failures){
		printf("shell prefs selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("shell prefs selftest: all checks passed\n");
	return 0;
}
