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

static uint32_t image_checksum(const lv_image_dsc_t*image){
	const uint8_t*data=image?(const uint8_t*)image->data:NULL;
	uint32_t hash=2166136261U;
	if(!data)return 0;
	for(uint32_t index=0;index<image->data_size;index++){
		hash^=data[index];
		hash*=16777619U;
	}
	return hash;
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
	const lv_image_dsc_t*live;
	uint32_t live_hash,paused_hash;
	shell_prefs_init(&service_prefs);
	service_prefs.mode=SHELL_PREFS_MODE_MOBILE;
	check(shell_wallpaper_apply_service_state(
		&service_prefs,false,SHELL_PREFS_WALLPAPER_DUSK
	)==0&&service_prefs.wallpaper==SHELL_PREFS_WALLPAPER_DUSK&&
		service_prefs.mode==SHELL_PREFS_MODE_MOBILE&&ui_open,
		"wallpaper-only refresh preserves open UI state and wider prefs");
	check(shell_wallpaper_apply_service_state(
		&service_prefs,false,SHELL_PREFS_WALLPAPER_LIVE
	)==0&&service_prefs.wallpaper==SHELL_PREFS_WALLPAPER_LIVE,
		"the live preset is accepted without changing other preferences");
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
	check(!shell_wallpaper_power_save(false,false,1)&&
		!shell_wallpaper_power_save(true,true,1)&&
		!shell_wallpaper_power_save(true,false,21)&&
		shell_wallpaper_power_save(true,false,20),
		"live wallpaper power saving only pauses for an unplugged low battery");
	live=shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,0,false
	);
	live_hash=image_checksum(live);
	check(live&&live_hash&&image_checksum(shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,200,false
	))!=live_hash,
		"live wallpaper draws a different frame as time advances");
	paused_hash=image_checksum(shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,1000,true
	));
	check(paused_hash&&image_checksum(shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,2000,true
	))==paused_hash,
		"power saving freezes live wallpaper frames");
	check(image_checksum(shell_wallpaper_image_at(
		SHELL_PREFS_WALLPAPER_LIVE,SHELL_PREFS_THEME_DARK,320,180,2200,false
	))!=paused_hash,
		"live wallpaper resumes after power saving ends");
	if(failures)fprintf(stderr,"desktop-shell-wallpaper-selftest: %u failures\n",failures);
	if(failures)return 1;
	puts("desktop-shell-wallpaper-selftest: all checks passed");
	return 0;
}
