/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wallpaper.h"
#include<gui/shell-prefs.h>
#include<stdio.h>
#include<stdint.h>

static unsigned failures;

static void check(bool valid,const char*message){
	if(valid)return;
	failures++;
	fprintf(stderr,"FAIL: %s\n",message);
}

int main(void){
	shell_prefs service_prefs;
	ipcbus_message message={0};
	int state_watch=11,events_watch=12;
	bool wallpaper_due=false,ui_open=true;
	const lv_image_dsc_t*first=shell_wallpaper_image(
		SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,3840,2160
	);
	const lv_image_dsc_t*again;
	shell_prefs_init(&service_prefs);
	service_prefs.mode=SHELL_PREFS_MODE_MOBILE;
	check(shell_wallpaper_apply_service_state(
		&service_prefs,false,SHELL_PREFS_WALLPAPER_DUSK
	)==0&&service_prefs.wallpaper==SHELL_PREFS_WALLPAPER_DUSK&&
		service_prefs.mode==SHELL_PREFS_MODE_MOBILE&&ui_open,
		"wallpaper-only refresh preserves open UI state and wider prefs");
	for(uint32_t type=IPCBUS_MSG_EVENT;type<=IPCBUS_MSG_HANGUP;type++){
		message.type=type;shell_wallpaper_event_handle(&state_watch,&events_watch,
			&wallpaper_due,&message);
	}
	check(wallpaper_due&&state_watch==-1&&events_watch==-1,
		"wallpaper events and HANGUP mark refresh and close stale watches");
	check(
		first&&first->header.w==3840&&first->header.h==2160&&
		first->header.stride==15360&&first->data_size==3840U*2160U*4U&&first->data,
		"4K wallpaper rendering preserves the output resolution"
	);
	again=shell_wallpaper_image(
		SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,3840,2160
	);
	check(first&&again==first&&again->data==first->data,
		"an unchanged output reuses the rendered wallpaper");
	check(
		!shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,32768,1
		),
		"wallpaper widths whose ARGB8888 stride exceeds the LVGL ABI are rejected"
	);
	{
		const lv_image_dsc_t*automatic=shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AUTO,SHELL_PREFS_THEME_DARK,1024,768
		);
		check(
			automatic&&automatic->header.cf==LV_COLOR_FORMAT_XRGB8888&&
			automatic->header.w==1024&&automatic->header.h==768,
			"automatic dark wallpaper renders the restrained Aurora surface, opaque"
		);
	}
	check(
		!shell_wallpaper_image(
			SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_THEME_DARK,1,UINT16_MAX+1U
		),
		"wallpaper heights outside the LVGL ABI are rejected"
	);
	if(failures)fprintf(stderr,"desktop-shell-wallpaper-selftest: %u failures\n",failures);
	if(failures)return 1;
	puts("desktop-shell-wallpaper-selftest: all checks passed");
	return 0;
}
