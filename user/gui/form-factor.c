/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/form-factor.h>
#include <gui/window-client.h>
#include <errno.h>
#include <string.h>
#include <limits.h>

static uint64_t gui_isqrt(uint64_t value){
	uint64_t root=0;
	uint64_t bit=UINT64_C(1)<<62;
	if(!value)return 0;
	while(bit>value)bit>>=2;
	while(bit){
		if(value>=root+bit){
			value-=root+bit;
			root=(root>>1)+bit;
		}else root>>=1;
		bit>>=2;
	}
	return root;
}

static bool gui_display_is_large(const gui_display_info*display){
	uint64_t diagonal;
	if(!display)return false;
	if(display->physical_size&&display->width_mm&&display->height_mm){
		diagonal=gui_isqrt(
			(uint64_t)display->width_mm*display->width_mm+
			(uint64_t)display->height_mm*display->height_mm
		);
		if(diagonal>=GUI_FORM_FACTOR_TABLET_MIN_MM)return true;
	}
	/* Without panel dimensions a wide touch output uses the same placement policy. */
	return display->width>=1024U&&display->width>=display->height;
}

gui_form_factor gui_form_factor_select(
	shell_prefs_mode mode,const gui_display_info*display
){
	if(mode==SHELL_PREFS_MODE_MOBILE||mode==SHELL_PREFS_MODE_HANDHELD)
		return GUI_FORM_FACTOR_PHONE;
	if(mode==SHELL_PREFS_MODE_TABLET)return GUI_FORM_FACTOR_TABLET;
	if(mode==SHELL_PREFS_MODE_DESKTOP)return GUI_FORM_FACTOR_DESKTOP;
	if(!display)return GUI_FORM_FACTOR_PHONE;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_DESKTOP)
		return GUI_FORM_FACTOR_DESKTOP;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_HANDHELD)
		return GUI_FORM_FACTOR_PHONE;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_TABLET)
		return GUI_FORM_FACTOR_TABLET;
	if(display->stylus&&display->touch)return GUI_FORM_FACTOR_TABLET;
	if(display->touch&&gui_display_is_large(display))return GUI_FORM_FACTOR_TABLET;
	if(!display->touch)return display->width>=display->height?
		GUI_FORM_FACTOR_DESKTOP:GUI_FORM_FACTOR_PHONE;
	return GUI_FORM_FACTOR_PHONE;
}

void gui_form_factor_policy_init(
	gui_form_factor_policy*policy,gui_form_factor factor
){
	if(!policy)return;
	*policy=(gui_form_factor_policy){
		.factor=factor,
		.touch_first=factor!=GUI_FORM_FACTOR_DESKTOP,
		.landscape=factor!=GUI_FORM_FACTOR_PHONE,
		.split=true,
		.floating=true,
		.decorations=factor!=GUI_FORM_FACTOR_PHONE,
		.one_handed=factor==GUI_FORM_FACTOR_PHONE,
		.minimum_split_pane_dp=320U,
	};
}

int gui_form_factor_display_info(
	gui_display_info*display,const gui_window_caps*caps
){
	if(!display||!caps){errno=EINVAL;return -1;}
	*display=(gui_display_info){
		.width=caps->width,
		.height=caps->height,
		.width_mm=caps->width_mm,
		.height_mm=caps->height_mm,
		.dpi=caps->dpi_x,
		.firmware_form_factor=caps->form_factor,
		.physical_size=(caps->features&WINDOW_FEATURE_PHYSICAL_SIZE)!=0&&
			caps->width_mm&&caps->height_mm,
		.touch=(caps->features&WINDOW_FEATURE_TOUCH_INPUT)!=0,
		.stylus=(caps->features&WINDOW_FEATURE_STYLUS_INPUT)!=0,
	};
	return 0;
}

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

const char*gui_form_factor_name(gui_form_factor factor){
	switch(factor){
	case GUI_FORM_FACTOR_TABLET:return "tablet";
	case GUI_FORM_FACTOR_DESKTOP:return "desktop";
	default:return "phone";
	}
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
