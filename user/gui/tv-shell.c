/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/tv-shell.h>
#include<gui/window-client.h>
#include<errno.h>

shell_prefs_mode gui_tv_resolve_mode(
	shell_prefs_mode mode,uint32_t features,uint32_t form_factor
){
	uint32_t sink=WINDOW_FEATURE_EXTERNAL_OUTPUT|WINDOW_FEATURE_TV_SINK;
	if(mode==SHELL_PREFS_MODE_AUTO&&(features&sink)==sink&&
		form_factor!=WINDOW_FORM_FACTOR_HANDHELD)return SHELL_PREFS_MODE_TV;
	return mode;
}

uint32_t gui_tv_resolve_dpi(
	shell_prefs_mode mode,uint32_t features,uint32_t form_factor,
	uint32_t configured,uint32_t detected
){
	uint32_t dpi=shell_prefs_resolve_dpi(configured,detected);
	uint64_t scaled;
	if(configured||
		gui_tv_resolve_mode(mode,features,form_factor)!=SHELL_PREFS_MODE_TV)return dpi;
	scaled=((uint64_t)dpi*GUI_TV_UI_SCALE_PERCENT+50U)/100U;
	return scaled>SHELL_PREFS_DPI_MAX?SHELL_PREFS_DPI_MAX:(uint32_t)scaled;
}

static uint32_t gui_tv_overscan_pixels(uint32_t per_mille,uint32_t length){
	return (uint32_t)(((uint64_t)per_mille*length+SHELL_PREFS_OVERSCAN_SCALE/2U)/
		SHELL_PREFS_OVERSCAN_SCALE);
}

int gui_tv_workspace_rect(
	const gui_rect*output,const shell_prefs*prefs,uint32_t dpi,gui_rect*rect
){
	uint64_t left,top,right,bottom;
	uint32_t inset;
	if(!output||!prefs||!rect||!output->width||!output->height){
		errno=EINVAL;
		return -1;
	}
	inset=shell_prefs_scale(GUI_TV_CONTENT_INSET_DP,dpi);
	left=(uint64_t)gui_tv_overscan_pixels(prefs->overscan_left,output->width)+inset;
	right=(uint64_t)gui_tv_overscan_pixels(prefs->overscan_right,output->width)+inset;
	top=(uint64_t)gui_tv_overscan_pixels(prefs->overscan_top,output->height)+inset;
	bottom=(uint64_t)gui_tv_overscan_pixels(prefs->overscan_bottom,output->height)+inset;
	if(left+right>output->width-output->width/4U||
		top+bottom>output->height-output->height/4U){
		errno=ENOSPC;
		return -1;
	}
	*rect=(gui_rect){
		.x=output->x+(int32_t)left,
		.y=output->y+(int32_t)top,
		.width=output->width-(uint32_t)(left+right),
		.height=output->height-(uint32_t)(top+bottom),
	};
	return 0;
}
