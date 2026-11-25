/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/form-factor.h>
#include <errno.h>
#include <string.h>

static uint32_t gui_length_dp(uint32_t pixels,uint32_t dpi){
	uint64_t value;
	if(!dpi)dpi=SHELL_PREFS_DPI_DEFAULT;
	value=(uint64_t)pixels*160U/dpi;
	return value>UINT32_MAX?UINT32_MAX:(uint32_t)value;
}

static gui_size_class gui_width_class(uint32_t dp){
	if(dp<600U)return GUI_SIZE_CLASS_COMPACT;
	if(dp<840U)return GUI_SIZE_CLASS_MEDIUM;
	return GUI_SIZE_CLASS_EXPANDED;
}

static gui_size_class gui_height_class(uint32_t dp){
	if(dp<480U)return GUI_SIZE_CLASS_COMPACT;
	if(dp<900U)return GUI_SIZE_CLASS_MEDIUM;
	return GUI_SIZE_CLASS_EXPANDED;
}

int gui_layout_measure(
	uint32_t width,uint32_t height,uint32_t dpi,
	gui_layout_metrics*metrics
){
	if(!metrics||!width||!height){errno=EINVAL;return -1;}
	metrics->width_dp=gui_length_dp(width,dpi);
	metrics->height_dp=gui_length_dp(height,dpi);
	metrics->width_class=gui_width_class(metrics->width_dp);
	metrics->height_class=gui_height_class(metrics->height_dp);
	return 0;
}

const char*gui_size_class_name(gui_size_class size_class){
	switch(size_class){
	case GUI_SIZE_CLASS_COMPACT:return "compact";
	case GUI_SIZE_CLASS_MEDIUM:return "medium";
	case GUI_SIZE_CLASS_EXPANDED:return "expanded";
	default:return NULL;
	}
}

int gui_size_class_parse(const char*name,gui_size_class*size_class){
	if(!name||!size_class){errno=EINVAL;return -1;}
	if(!strcmp(name,"compact"))*size_class=GUI_SIZE_CLASS_COMPACT;
	else if(!strcmp(name,"medium"))*size_class=GUI_SIZE_CLASS_MEDIUM;
	else if(!strcmp(name,"expanded"))*size_class=GUI_SIZE_CLASS_EXPANDED;
	else{errno=EINVAL;return -1;}
	return 0;
}
