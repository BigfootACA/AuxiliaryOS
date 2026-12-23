/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<gui/tv-shell.h>

uint32_t wm_tv_ui_dpi(const wm_state*state){
	return gui_tv_resolve_dpi(
		wm_effective_mode(state),state->output_features,
		state->display_info.firmware_form_factor,
		state->configured_dpi,state->output_dpi
	);
}

/* A windowed task stays where the television shows it; fullscreen content keeps the output. */
void wm_tv_clip_geometry(const wm_state*state,wm_frame_geometry*geometry){
	gui_rect output={.width=state->output_width,.height=state->output_height},safe;
	int64_t left,top,right,bottom;
	if(gui_tv_workspace_rect(&output,&state->prefs,wm_tv_ui_dpi(state),&safe)<0)return;
	left=geometry->x>safe.x?geometry->x:safe.x;
	top=geometry->y>safe.y?geometry->y:safe.y;
	right=(int64_t)geometry->x+geometry->width;
	bottom=(int64_t)geometry->y+geometry->height;
	if(right>(int64_t)safe.x+safe.width)right=(int64_t)safe.x+safe.width;
	if(bottom>(int64_t)safe.y+safe.height)bottom=(int64_t)safe.y+safe.height;
	if(right<=left||bottom<=top)return;
	geometry->x=(int32_t)left;
	geometry->y=(int32_t)top;
	geometry->width=(uint32_t)(right-left);
	geometry->height=(uint32_t)(bottom-top);
}
