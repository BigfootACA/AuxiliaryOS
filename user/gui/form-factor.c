/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/form-factor.h>
#include <gui/window-client.h>
#include <errno.h>
#include <string.h>
#include <limits.h>

const char*gui_fold_posture_name(gui_fold_posture posture){
	switch(posture){
	case GUI_FOLD_FLAT:return "flat";
	case GUI_FOLD_CLOSED:return "folded";
	case GUI_FOLD_TABLETOP:return "tabletop";
	case GUI_FOLD_BOOK:return "book";
	default:return "unknown";
	}
}

gui_fold_posture gui_fold_selection(gui_fold_posture previous,gui_fold_posture posture){
	if(posture==GUI_FOLD_BOOK)return previous;
	return posture;
}

bool gui_fold_posture_adjacent(gui_fold_posture first,gui_fold_posture second){
	return first>=GUI_FOLD_TABLETOP&&first<=GUI_FOLD_BOOK&&
		second>=GUI_FOLD_TABLETOP&&second<=GUI_FOLD_BOOK;
}

gui_fold_posture gui_fold_posture_read(ipcbus_view sample){
	bool available;
	int64_t angle;
	size_t length;
	const char*name;
	if(!ipcbus_view_bool(ipcbus_view_get(sample,"available"),&available)||!available||
		!ipcbus_view_int(ipcbus_view_get(sample,"angle"),&angle)||angle<0||angle>180||
		!(name=ipcbus_view_string(ipcbus_view_get(sample,"posture"),&length)))
		return GUI_FOLD_UNKNOWN;
	for(gui_fold_posture p=GUI_FOLD_CLOSED;p<=GUI_FOLD_BOOK;p++){
		const char*expected=gui_fold_posture_name(p);
		if(length==strlen(expected)&&!memcmp(name,expected,length))return p;
	}
	return GUI_FOLD_UNKNOWN;
}

bool gui_tabletop_regions(const gui_rect*work,uint32_t height,
	uint32_t gap,gui_rect regions[2]){
	uint32_t top,bottom,end;
	if(!work||!regions||!height||height>INT32_MAX||gap>=height||
		work->x<0||work->y<0||!work->width||
		(uint64_t)(uint32_t)work->x+work->width>INT32_MAX||
		(uint64_t)(uint32_t)work->y+work->height>height)return false;
	top=(height-gap)/2U;
	bottom=top+gap;
	end=(uint32_t)work->y+work->height;
	if((uint32_t)work->y>=top||end<=bottom)return false;
	regions[0]=(gui_rect){work->x,work->y,work->width,top-(uint32_t)work->y};
	regions[1]=(gui_rect){work->x,(int32_t)bottom,work->width,end-bottom};
	return true;
}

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
		/* A measured panel is what it measures, also when a handset is held sideways. */
		return diagonal>=GUI_FORM_FACTOR_TABLET_MIN_MM;
	}
	/* Without panel dimensions a wide touch output uses the same placement policy. */
	return display->width>=1024U&&display->width>=display->height;
}

static gui_form_factor gui_form_factor_undocked(
	shell_prefs_mode mode,const gui_display_info*display
){
	if(mode==SHELL_PREFS_MODE_MOBILE||mode==SHELL_PREFS_MODE_HANDHELD||
		mode==SHELL_PREFS_MODE_CAR)
		return GUI_FORM_FACTOR_PHONE;
	if(mode==SHELL_PREFS_MODE_TABLET)return GUI_FORM_FACTOR_TABLET;
	if(mode==SHELL_PREFS_MODE_DESKTOP)return GUI_FORM_FACTOR_DESKTOP;
	/* Automatic TV is decided by the caller, from the output's declared sink. */
	if(mode==SHELL_PREFS_MODE_TV)return GUI_FORM_FACTOR_TV;
	if(!display)return GUI_FORM_FACTOR_PHONE;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_DESKTOP)
		return GUI_FORM_FACTOR_DESKTOP;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_HANDHELD)
		return GUI_FORM_FACTOR_PHONE;
	if(display->firmware_form_factor==WINDOW_FORM_FACTOR_TABLET)
		return GUI_FORM_FACTOR_TABLET;
	if(display->posture==GUI_FOLD_CLOSED)return GUI_FORM_FACTOR_PHONE;
	if(display->posture==GUI_FOLD_FLAT||display->posture==GUI_FOLD_TABLETOP)
		return GUI_FORM_FACTOR_TABLET;
	if(display->stylus&&display->touch)return GUI_FORM_FACTOR_TABLET;
	if(display->touch&&gui_display_is_large(display))return GUI_FORM_FACTOR_TABLET;
	if(!display->touch)return display->width>=display->height?
		GUI_FORM_FACTOR_DESKTOP:GUI_FORM_FACTOR_PHONE;
	return GUI_FORM_FACTOR_PHONE;
}

gui_form_factor gui_form_factor_select(
	shell_prefs_mode mode,const gui_display_info*display
){
	gui_form_factor factor=gui_form_factor_undocked(mode,display);
	/*
	 * A tablet that is docked, or has both a keyboard and a mouse, is used like
	 * a laptop, unless a mode was chosen; a phone keeps its own layout.
	 */
	if(mode==SHELL_PREFS_MODE_AUTO&&factor==GUI_FORM_FACTOR_TABLET&&display&&
		(display->keyboard_dock||(display->keyboard&&display->pointer)))
		return GUI_FORM_FACTOR_DESKTOP;
	return factor;
}

void gui_form_factor_policy_init(
	gui_form_factor_policy*policy,gui_form_factor factor
){
	if(!policy)return;
	*policy=(gui_form_factor_policy){
		.factor=factor,
		.touch_first=factor!=GUI_FORM_FACTOR_DESKTOP&&factor!=GUI_FORM_FACTOR_TV,
		.landscape=factor!=GUI_FORM_FACTOR_PHONE,
		/* A television shows one task at a time. */
		.split=factor!=GUI_FORM_FACTOR_TV,
		.floating=factor!=GUI_FORM_FACTOR_TV,
		/* Elsewhere a window fills the screen; a tablet frames only those side by side or floating. */
		.decorations=factor==GUI_FORM_FACTOR_DESKTOP,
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
		.keyboard=(caps->features&WINDOW_FEATURE_KEYBOARD_INPUT)!=0,
		.pointer=(caps->features&WINDOW_FEATURE_POINTER_INPUT)!=0,
		.keyboard_dock=(caps->features&WINDOW_FEATURE_KEYBOARD_DOCK)!=0,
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
	case GUI_FORM_FACTOR_TV:return "tv";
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
