/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"window.h"

int apphost_run_window(
	struct aux_lv_app_host*host,const pkgd_activity*activity
){
	shell_prefs prefs;
	gui_window_caps caps;
	uint32_t width,height;

	width=activity->preferred_width>0?activity->preferred_width:360;
	height=activity->preferred_height>0?activity->preferred_height:280;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host->dpi=aux_lv_app_output_dpi(host->output,prefs.dpi,&caps);
	host->width=shell_prefs_scale(width,host->dpi);
	host->height=shell_prefs_scale(height,host->dpi);
	if(caps.width&&host->width>caps.width)host->width=caps.width;
	if(caps.height&&host->height>caps.height)host->height=caps.height;
	host->no_keyboard_focus=activity->no_keyboard_focus;
	host->fullscreen=activity->fullscreen;
	if(host->fullscreen&&caps.width&&caps.height){
		host->width=caps.width;
		host->height=caps.height;
	}
	return aux_lv_app_run(host);
}
