/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/shell-prefs.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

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
		!first.rotation_locked,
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
	strcpy(first.lock_pin_hash,"stored");
	check(shell_prefs_save(&first,path)==0,"preferences save succeeds");
	shell_prefs_init(&second);
	check(shell_prefs_load(&second,path)==0&&
		!memcmp(&first,&second,sizeof(first)),"preferences round-trip preserves state");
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
	check(write_text(path,"version=1\nbrightness=200\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"out-of-range brightness is rejected");
	check(write_text(path,"version=1\npointer_speed=5\n")<0||
		(shell_prefs_load(&prefs,path)<0&&errno==EINVAL),"out-of-range pointer speed is rejected");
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

int main(void){
	char path[]="shell-prefs-selftest-XXXXXX";
	int fd=mkstemp(path);
	if(fd<0){
		printf("shell prefs selftest: setup failed: %s\n",strerror(errno));
		return 1;
	}
	(void)close(fd);
	test_defaults_and_round_trip(path);
	test_parser_errors(path);
	test_rotated_cutout();
	test_eink_mode();
	test_watch_mode();
	(void)unlink(path);
	if(failures){
		printf("shell prefs selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("shell prefs selftest: all checks passed\n");
	return 0;
}
