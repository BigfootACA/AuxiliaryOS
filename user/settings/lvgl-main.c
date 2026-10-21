/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include"menu.h"
#include"live-information.h"
#include"datetime.h"
#include<gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/style.h>
#include<gui/scroll.h>
#include<gui/shell-prefs.h>
#include<gui/theme.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/un.h>
#include<unistd.h>

typedef struct settings_ctx{
	shell_prefs prefs;
	settings_live_information information;
	lv_obj_t*screen;
	char socket_path[UNIX_PATH_MAX];
	char status[128];
	settings_pin_entry pin;
	settings_cutout_entry cutout;
	settings_menu menu;
	int32_t row_top;
	uint32_t viewport_width;
	uint32_t viewport_height;
	uint32_t window_id;
	unsigned output;
	/* Density the output reports, 0 when unknown; shown and stepped from when dpi is automatic. */
	uint32_t output_dpi;
	bool focused;
	bool ime_visible;
	bool viewport_pending;
	bool touch_scrolling;
	uint32_t touch_slot;
	int32_t touch_last_y;
	int64_t touch_scroll_pixels;
	gui_scroll_axis_input wheel_input;
}settings_ctx;

static settings_ctx settings_main;

/* Row metrics follow the shared style, so a phone gets touch-sized rows. */
/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define SETTINGS_WINDOW_WIDTH 480U
#define SETTINGS_WINDOW_HEIGHT 520U
#define SETTINGS_ROW_HEIGHT ((uint32_t)gui_style_current()->row)
#define SETTINGS_DEFAULT_ROW_TOP ((int32_t)gui_style_current()->pad)

static int settings_save(void*opaque,const shell_prefs*prefs){
	(void)opaque;
	return shell_prefs_save(prefs,NULL);
}

static int settings_notify(void*opaque){
	(void)opaque;
	return gui_wm_client_reload_prefs(settings_main.socket_path);
}

static const settings_preferences_ops settings_preferences={
	.save=settings_save,
	.notify=settings_notify,
};

static int settings_save_notify(const shell_prefs*previous){
	return settings_preferences_commit(
		&settings_main.prefs,previous,&settings_preferences,NULL,
		settings_main.status,sizeof(settings_main.status)
	);
}

static void settings_status_error(const char*operation,int error){
	snprintf(
		settings_main.status,sizeof(settings_main.status),"%s failed: %s",
		operation,strerror(error?:EIO)
	);
}

static void settings_show_home(void);
static void settings_page_display(void*user);
static void settings_page_lock(void*user);
static void settings_page_pin(void*user);
static void settings_page_cutout(void*user);

static void settings_sync_ime(void){
	bool requested=settings_pin_entry_wants_ime(
		&settings_main.pin,settings_main.focused,
		settings_main.window_id!=WINDOW_UAPI_ID_AUTO
	)||settings_cutout_entry_wants_ime(
		&settings_main.cutout,settings_main.focused,
		settings_main.window_id!=WINDOW_UAPI_ID_AUTO
	);
	if(requested==settings_main.ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(
		settings_main.socket_path,settings_main.window_id
	);
	else (void)gui_wm_client_ime_hide(settings_main.socket_path);
	settings_main.ime_visible=requested;
}

static void settings_back(void*user){
	(void)user;
	settings_show_home();
}

static void settings_set_mode(void*user){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.mode=(shell_prefs_mode)(uintptr_t)user;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_set_theme(void*user){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.theme=(shell_prefs_theme)(uintptr_t)user;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_set_wallpaper(void*user){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.wallpaper=(shell_prefs_wallpaper)(uintptr_t)user;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_set_nav(void*user){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.nav=(shell_prefs_nav)(uintptr_t)user;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_set_language(void*user){
	const char*locale=(const char*)user;
	shell_prefs previous=settings_main.prefs;
	if(!locale||!locale[0])return;
	if(strlen(locale)>=sizeof(settings_main.prefs.language))return;
	memcpy(settings_main.prefs.language,locale,strlen(locale)+1);
	(void)gui_i18n_set_locale(locale);
	if(settings_save_notify(&previous)<0)
		(void)gui_i18n_set_locale(settings_main.prefs.language);
	settings_show_home();
}

/* The density in use: an automatic dpi resolves to the output's report. */
static uint32_t settings_effective_dpi(void){
	return shell_prefs_resolve_dpi(settings_main.prefs.dpi,settings_main.output_dpi);
}

static void settings_dpi_dec(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.dpi=settings_preferences_step_dpi(
		settings_effective_dpi(),false
	);
	if(settings_main.prefs.dpi==previous.dpi){
		settings_show_home();
		return;
	}
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_dpi_inc(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.dpi=settings_preferences_step_dpi(
		settings_effective_dpi(),true
	);
	if(settings_main.prefs.dpi==previous.dpi){
		settings_show_home();
		return;
	}
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_toggle_lock(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.lock_enabled=!settings_main.prefs.lock_enabled;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_set_idle_lock(void*user){
	uint32_t seconds=(uint32_t)(uintptr_t)user;
	shell_prefs previous=settings_main.prefs;
	if(!settings_preferences_idle_lock_option_for_seconds(seconds)){
		settings_status_error("Lock timeout",EINVAL);
		settings_page_lock(NULL);
		return;
	}
	if(seconds==settings_main.prefs.idle_lock_sec){
		settings_page_lock(NULL);
		return;
	}
	settings_main.prefs.idle_lock_sec=seconds;
	(void)settings_save_notify(&previous);
	settings_page_lock(NULL);
}

static void settings_set_pin(void*user){
	(void)user;
	settings_main.status[0]=0;
	settings_pin_entry_begin(&settings_main.pin);
	settings_page_pin(NULL);
	settings_sync_ime();
}

static void settings_clear_pin(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.lock_pin_hash[0]=0;
	(void)settings_save_notify(&previous);
	settings_show_home();
}

static void settings_cancel_pin(void*user){
	(void)user;
	settings_pin_entry_cancel(&settings_main.pin);
	settings_sync_ime();
	settings_page_lock(NULL);
}

static void settings_pin_digit(void*user){
	unsigned digit=(unsigned)(uintptr_t)user;
	if(settings_pin_entry_digit(&settings_main.pin,digit)>0)
		settings_page_pin(NULL);
}

static void settings_pin_backspace(void*user){
	(void)user;
	if(settings_pin_entry_backspace(&settings_main.pin)>=0)
		settings_page_pin(NULL);
}

static void settings_pin_submit(void*user){
	char pin[SETTINGS_PIN_MAX_LENGTH+1U]={0};
	shell_prefs previous=settings_main.prefs;
	int result,saved;
	(void)user;
	result=settings_pin_entry_submit(&settings_main.pin,pin,sizeof(pin));
	if(result<0){
		settings_status_error("PIN",errno);
		settings_page_pin(NULL);
		return;
	}
	if(result!=SETTINGS_PIN_SUBMIT_COMPLETE){
		settings_page_pin(NULL);
		return;
	}
	settings_sync_ime();
	if(settings_preferences_set_pin(&settings_main.prefs,pin)<0){
		saved=errno?:EIO;
		memset(pin,0,sizeof(pin));
		settings_main.prefs=previous;
		settings_status_error("PIN",saved);
		errno=saved;
		settings_page_lock(NULL);
		return;
	}
	memset(pin,0,sizeof(pin));
	(void)settings_save_notify(&previous);
	settings_page_lock(NULL);
}

static void settings_edit_cutout(void*user){
	(void)user;
	settings_main.status[0]=0;
	settings_cutout_entry_begin(&settings_main.cutout,&settings_main.prefs);
	settings_page_cutout(NULL);
	settings_sync_ime();
}

static void settings_clear_cutout(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.cutout_x=0;
	settings_main.prefs.cutout_y=0;
	settings_main.prefs.cutout_w=0;
	settings_main.prefs.cutout_h=0;
	(void)settings_save_notify(&previous);
	settings_page_display(NULL);
}

static void settings_cancel_cutout(void*user){
	(void)user;
	settings_cutout_entry_cancel(&settings_main.cutout);
	settings_sync_ime();
	settings_page_display(NULL);
}

static void settings_cutout_digit(void*user){
	unsigned digit=(unsigned)(uintptr_t)user;
	if(settings_cutout_entry_digit(&settings_main.cutout,digit)>0)
		settings_page_cutout(NULL);
}

static void settings_cutout_sign(void*user){
	(void)user;
	if(settings_cutout_entry_toggle_sign(&settings_main.cutout)>0)
		settings_page_cutout(NULL);
}

static void settings_cutout_backspace(void*user){
	(void)user;
	if(settings_cutout_entry_backspace(&settings_main.cutout)>=0)
		settings_page_cutout(NULL);
}

static void settings_cutout_submit(void*user){
	shell_prefs previous=settings_main.prefs;
	int result;
	(void)user;
	result=settings_cutout_entry_submit(&settings_main.cutout,&settings_main.prefs);
	if(result<0){
		settings_status_error("Cutout",errno);
		settings_page_cutout(NULL);
		return;
	}
	if(result!=SETTINGS_CUTOUT_SUBMIT_COMPLETE){
		settings_page_cutout(NULL);
		return;
	}
	settings_sync_ime();
	(void)settings_save_notify(&previous);
	settings_page_display(NULL);
}

static void settings_reset_rows(void){
	settings_row_menu_reset(&settings_main.menu);
	settings_main.row_top=SETTINGS_DEFAULT_ROW_TOP;
	settings_main.viewport_pending=true;
}

static void settings_reset_rows_callback(void*user){
	(void)user;
	settings_reset_rows();
}

static void settings_add_button(
	lv_obj_t*parent,const char*label,void(*cb)(void*user),void*user
){
	(void)parent;
	if(!label||settings_row_menu_add(&settings_main.menu,label,cb,user)==0)return;
	settings_status_error("Build menu",errno);
}

/*
 * Only rows that fit whole count as visible. Rounding up used to hide the last
 * row behind the bottom edge and left nothing to scroll to, because the list
 * believed it was already showing everything.
 */
static size_t settings_visible_rows(void){
	uint32_t top=settings_main.row_top>0?(uint32_t)settings_main.row_top:0;
	uint32_t height=settings_main.viewport_height?:520U;
	size_t rows;
	if(height<=top+SETTINGS_ROW_HEIGHT)return 1;
	rows=(size_t)((height-top)/SETTINGS_ROW_HEIGHT);
	return rows?:1;
}

static void settings_follow_focus(void){
	(void)settings_row_menu_ensure_visible(
		&settings_main.menu,settings_visible_rows()
	);
}

static bool settings_move_focus(bool forward){
	if(!settings_row_menu_move(&settings_main.menu,forward))return false;
	settings_follow_focus();
	return true;
}

static bool settings_focus_edge(bool last){
	if(!settings_row_menu_edge(&settings_main.menu,last))return false;
	settings_follow_focus();
	return true;
}

static bool settings_scroll_page(bool forward){
	size_t visible=settings_visible_rows();
	int rows=(int)(visible>1U?visible-1U:1U);
	return settings_row_menu_scroll(
		&settings_main.menu,forward?rows:-rows,visible
	);
}

static int settings_touch_scroll(const struct window_event*event){
	int32_t current;
	int rows;
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		if(event->input.local_y<INT32_MIN||event->input.local_y>INT32_MAX)return 0;
		settings_main.touch_scrolling=true;
		settings_main.touch_slot=event->input.slot;
		settings_main.touch_last_y=(int32_t)event->input.local_y;
		settings_main.touch_scroll_pixels=0;
		return 0;
	}
	if(!settings_main.touch_scrolling||event->input.slot!=settings_main.touch_slot)return 0;
	if(event->type==WINDOW_EVENT_TOUCH_UP||event->type==WINDOW_EVENT_TOUCH_CANCEL){
		settings_main.touch_scrolling=false;
		settings_main.touch_scroll_pixels=0;
		return 0;
	}
	if(event->type!=WINDOW_EVENT_TOUCH_MOTION||
		event->input.local_y<INT32_MIN||event->input.local_y>INT32_MAX)return 0;
	current=(int32_t)event->input.local_y;
	settings_main.touch_scroll_pixels+=(int64_t)settings_main.touch_last_y-current;
	settings_main.touch_last_y=current;
	rows=(int)(settings_main.touch_scroll_pixels/(int64_t)SETTINGS_ROW_HEIGHT);
	if(!rows)return 0;
	settings_main.touch_scroll_pixels-=(int64_t)rows*SETTINGS_ROW_HEIGHT;
	return settings_row_menu_scroll(
		&settings_main.menu,rows,settings_visible_rows()
	)?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
}

static int settings_event_redraw(int result,bool changed){
	return result==AUX_LV_APP_EVENT_NONE&&changed?
		AUX_LV_APP_EVENT_REDRAW:result;
}

static bool settings_activate_focus(void){
	void(*action)(void*user);
	void*user;
	(void)settings_row_menu_normalize(&settings_main.menu);
	if(settings_main.menu.focused>=settings_main.menu.count)return false;
	action=settings_main.menu.rows[settings_main.menu.focused].action;
	user=settings_main.menu.rows[settings_main.menu.focused].user;
	if(!action)return false;
	action(user);
	return true;
}

static uint32_t settings_pixel(gui_color color){
	return ((uint32_t)color.alpha<<24)|((uint32_t)color.red<<16)|
		((uint32_t)color.green<<8)|(uint32_t)color.blue;
}

static lv_color_t settings_color(gui_color color){
	return lv_color_make(color.red,color.green,color.blue);
}

/* The saved theme can change while this window is open, so resolve per paint. */
static void settings_palette(gui_theme*palette){
	gui_theme_select(palette,settings_main.prefs.theme);
	palette->radius=gui_style_current()->radius;
}

static void settings_blit_focus(
	uint32_t*fb,uint32_t width,uint32_t height,int32_t row_y,uint32_t pixel
){
	const gui_style*style=gui_style_current();
	uint32_t inset=style->pad;
	uint32_t span=width>inset*2U?width-inset*2U:width;
	if(!fb||!width||!height||row_y<0||(uint32_t)row_y>=height)return;
	aux_lv_blit_round_rect(
		fb,width,height,(int32_t)inset,row_y,span,SETTINGS_ROW_HEIGHT,
		style->radius,pixel
	);
}

static void settings_blit(uint32_t*fb,uint32_t width,uint32_t height,void*opaque){
	size_t count,first,last;
	gui_theme palette;
	lv_color_t foreground;
	uint32_t background,focus;
	(void)opaque;
	/* The host checked that fb holds width by height; a maximised phone window passes 2048 rows. */
	if(!fb||!width||!height)return;
	settings_palette(&palette);
	foreground=settings_color(palette.foreground);
	background=settings_pixel(palette.background);
	focus=settings_pixel(gui_theme_blend(palette.accent,palette.background,72));
	settings_main.viewport_width=width,settings_main.viewport_height=height;
	/* Row metrics follow the window width, so a phone gets touch-sized rows. */
	if(gui_style_update(width))settings_main.viewport_pending=true;
	(void)aux_lv_fonts_init();
	count=(size_t)width*(size_t)height;
	for(size_t index=0;index<count;index++)fb[index]=background;
	if(settings_main.viewport_pending){
		(void)settings_row_menu_normalize(&settings_main.menu);
		settings_follow_focus();
		settings_main.viewport_pending=false;
	}
	first=settings_main.menu.first_visible;
	if(first>settings_main.menu.count)first=settings_main.menu.count;
	last=first+settings_visible_rows();
	if(last<first||last>settings_main.menu.count)last=settings_main.menu.count;
	if(settings_main.menu.count>settings_visible_rows()){
		/* A clipped list says so: the same bar shape the canvas apps draw. */
		const gui_style*style=gui_style_current();
		uint32_t bar=(uint32_t)style->unit+style->unit/2U;
		uint32_t top=(uint32_t)(settings_main.row_top>0?settings_main.row_top:0);
		uint32_t track=height>top?height-top:0;
		uint32_t thumb=track*settings_visible_rows()/settings_main.menu.count;
		uint32_t travel,offset;
		if(bar<4U)bar=4U;
		if(thumb<bar*3U)thumb=bar*3U;
		if(thumb>track)thumb=track;
		travel=track-thumb;
		offset=settings_main.menu.count>settings_visible_rows()?
			(uint32_t)(travel*first/
			(settings_main.menu.count-settings_visible_rows())):0;
		if(width>bar+2U)aux_lv_blit_round_rect(
			fb,width,height,(int32_t)(width-bar-2U),(int32_t)top,bar,track,
			bar/2U,settings_pixel(gui_theme_blend(
				palette.surface_alt,palette.background,150
			))
		);
		if(width>bar+2U)aux_lv_blit_round_rect(
			fb,width,height,(int32_t)(width-bar-2U),(int32_t)(top+offset),
			bar,thumb,bar/2U,settings_pixel(gui_theme_blend(
				palette.muted,palette.surface_alt,120
			))
		);
	}
	{
		const gui_style*style=gui_style_current();
		const lv_font_t*font=aux_lv_font_normal();
		int32_t line=font?(int32_t)lv_font_get_line_height(font):0;
		int32_t inset=(int32_t)style->pad*2;
		for(size_t index=first;index<last;index++){
			int32_t y=settings_main.row_top+
				(int32_t)((index-first)*SETTINGS_ROW_HEIGHT);
			int32_t text_y=y+((int32_t)SETTINGS_ROW_HEIGHT-line)/2;
			if(index==settings_main.menu.focused)
				settings_blit_focus(fb,width,height,y,focus);
			aux_lv_blit_ttf_text(
				fb,width,height,inset,text_y<y?y:text_y,
				font,settings_main.menu.rows[index].text,foreground
			);
		}
	}
}

static bool settings_click(int32_t x,int32_t y,void*opaque){
	size_t index;
	void(*action)(void*user);
	void*user;
	uint32_t width=settings_main.viewport_width?:480U;
	size_t first=settings_main.menu.first_visible;
	size_t last=first+settings_visible_rows();
	(void)opaque;
	if(first>settings_main.menu.count)first=settings_main.menu.count;
	if(last<first||last>settings_main.menu.count)last=settings_main.menu.count;
	for(index=first;index<last;index++){
		int32_t row_y=settings_main.row_top+(int32_t)((index-first)*SETTINGS_ROW_HEIGHT);
		if(x<16||x>=(int32_t)(width>16U?width-16U:width))continue;
		if(y<row_y||y>=row_y+(int32_t)SETTINGS_ROW_HEIGHT)continue;
		action=settings_main.menu.rows[index].action;
		user=settings_main.menu.rows[index].user;
		if(!action)return false;
		(void)settings_row_menu_focus(&settings_main.menu,index);
		fprintf(stderr,"settings: click %d,%d row %zu\n",x,y,index);
		action(user);
		return true;
	}
	return false;
}

static void settings_page_display(void*user){
	char dpi_text[32];
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	if(settings_main.status[0])settings_add_button(NULL,settings_main.status,NULL,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Mode: Auto"),settings_set_mode,
		(void*)(uintptr_t)SHELL_PREFS_MODE_AUTO
	);
	settings_add_button(
		NULL,gui_i18n_tr("Mode: Desktop"),settings_set_mode,
		(void*)(uintptr_t)SHELL_PREFS_MODE_DESKTOP
	);
	settings_add_button(
		NULL,gui_i18n_tr("Mode: Mobile"),settings_set_mode,
		(void*)(uintptr_t)SHELL_PREFS_MODE_MOBILE
	);
	snprintf(
		dpi_text,sizeof(dpi_text),"DPI %u%s (-)",(unsigned)settings_effective_dpi(),
		settings_main.prefs.dpi==SHELL_PREFS_DPI_AUTO?" auto":""
	);
	settings_add_button(NULL,dpi_text,settings_dpi_dec,NULL);
	snprintf(
		dpi_text,sizeof(dpi_text),"DPI %u%s (+)",(unsigned)settings_effective_dpi(),
		settings_main.prefs.dpi==SHELL_PREFS_DPI_AUTO?" auto":""
	);
	settings_add_button(NULL,dpi_text,settings_dpi_inc,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Configure cutout"),settings_edit_cutout,NULL
	);
	settings_add_button(
		NULL,gui_i18n_tr("Clear cutout"),settings_clear_cutout,NULL
	);
}

static void settings_page_theme(void*user){
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Dark"),settings_set_theme,
		(void*)(uintptr_t)SHELL_PREFS_THEME_DARK
	);
	settings_add_button(
		NULL,gui_i18n_tr("Light"),settings_set_theme,
		(void*)(uintptr_t)SHELL_PREFS_THEME_LIGHT
	);
	settings_add_button(
		NULL,gui_i18n_tr("High contrast"),settings_set_theme,
		(void*)(uintptr_t)SHELL_PREFS_THEME_HIGH_CONTRAST
	);
}

static const char*settings_wallpaper_label(shell_prefs_wallpaper wallpaper){
	switch(wallpaper){
	case SHELL_PREFS_WALLPAPER_AURORA:return gui_i18n_tr("Aurora");
	case SHELL_PREFS_WALLPAPER_DUSK:return gui_i18n_tr("Dusk");
	case SHELL_PREFS_WALLPAPER_MIST:return gui_i18n_tr("Mist");
	case SHELL_PREFS_WALLPAPER_SOLID:return gui_i18n_tr("Solid");
	default:return gui_i18n_tr("Auto");
	}
}

static void settings_page_wallpaper(void*user){
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Auto"),settings_set_wallpaper,
		(void*)(uintptr_t)SHELL_PREFS_WALLPAPER_AUTO
	);
	settings_add_button(
		NULL,gui_i18n_tr("Aurora"),settings_set_wallpaper,
		(void*)(uintptr_t)SHELL_PREFS_WALLPAPER_AURORA
	);
	settings_add_button(
		NULL,gui_i18n_tr("Dusk"),settings_set_wallpaper,
		(void*)(uintptr_t)SHELL_PREFS_WALLPAPER_DUSK
	);
	settings_add_button(
		NULL,gui_i18n_tr("Mist"),settings_set_wallpaper,
		(void*)(uintptr_t)SHELL_PREFS_WALLPAPER_MIST
	);
	settings_add_button(
		NULL,gui_i18n_tr("Solid"),settings_set_wallpaper,
		(void*)(uintptr_t)SHELL_PREFS_WALLPAPER_SOLID
	);
}

static void settings_page_nav(void*user){
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Bottom buttons"),settings_set_nav,
		(void*)(uintptr_t)SHELL_PREFS_NAV_BUTTONS
	);
	settings_add_button(
		NULL,gui_i18n_tr("Fullscreen gestures"),settings_set_nav,
		(void*)(uintptr_t)SHELL_PREFS_NAV_GESTURES
	);
}

static void settings_page_language(void*user){
	size_t index;
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	for(index=0;index<gui_i18n_locale_count();index++){
		const gui_i18n_locale_info*locale=gui_i18n_locale_at(index);
		if(!locale)continue;
		settings_add_button(
			NULL,locale->name,settings_set_language,(void*)locale->code
		);
	}
}

static void settings_page_lock(void*user){
	const settings_idle_lock_option*current,*option;
	char text[96];
	size_t index;
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	if(settings_main.status[0])settings_add_button(NULL,settings_main.status,NULL,NULL);
	snprintf(
		text,sizeof(text),"%s: %s",gui_i18n_tr("Lock"),
		settings_main.prefs.lock_enabled?
			gui_i18n_tr("Lock enabled"):gui_i18n_tr("Lock disabled")
	);
	settings_add_button(NULL,text,settings_toggle_lock,NULL);
	current=settings_preferences_idle_lock_option_for_seconds(
		settings_main.prefs.idle_lock_sec
	);
	if(current)snprintf(
		text,sizeof(text),"%s: %s",gui_i18n_tr("Lock timeout"),
		gui_i18n_tr(current->label)
	);
	else snprintf(
		text,sizeof(text),"%s: %u %s",gui_i18n_tr("Lock timeout"),
		(unsigned)settings_main.prefs.idle_lock_sec,
		gui_i18n_tr(settings_main.prefs.idle_lock_sec==1U?"second":"seconds")
	);
	settings_add_button(NULL,text,NULL,NULL);
	for(index=0;index<settings_preferences_idle_lock_option_count();index++){
		option=settings_preferences_idle_lock_option_at(index);
		if(!option)continue;
		if(option==current)snprintf(
			text,sizeof(text),"%s (%s)",gui_i18n_tr(option->label),
			gui_i18n_tr("Selected")
		);
		else snprintf(text,sizeof(text),"%s",gui_i18n_tr(option->label));
		settings_add_button(
			NULL,text,settings_set_idle_lock,(void*)(uintptr_t)option->seconds
		);
	}
	settings_add_button(
		NULL,gui_i18n_tr("Set PIN"),settings_set_pin,NULL
	);
	settings_add_button(NULL,gui_i18n_tr("Clear PIN"),settings_clear_pin,NULL);
}

static const char*settings_pin_feedback_text(settings_pin_feedback feedback){
	switch(feedback){
	case SETTINGS_PIN_FEEDBACK_TOO_SHORT:return gui_i18n_tr("PIN must contain at least 4 digits");
	case SETTINGS_PIN_FEEDBACK_MISMATCH:return gui_i18n_tr("PINs do not match");
	default:return NULL;
	}
}

static void settings_page_pin(void*user){
	char masked[SETTINGS_PIN_MAX_LENGTH+8U];
	const char*feedback;
	size_t length;
	(void)user;
	settings_reset_rows();
	settings_main.row_top=4;
	settings_add_button(
		NULL,gui_i18n_tr(
			settings_main.pin.stage==SETTINGS_PIN_STAGE_CONFIRM?"Confirm PIN":"Enter new PIN"
		),NULL,NULL
	);
	feedback=settings_pin_feedback_text(settings_main.pin.feedback);
	if(feedback)settings_add_button(NULL,feedback,NULL,NULL);
	length=strlen(settings_main.pin.input);
	memcpy(masked,"PIN: ",5U);
	memset(masked+5U,'*',length);
	masked[5U+length]=0;
	settings_add_button(NULL,masked,NULL,NULL);
	for(unsigned digit=1;digit<=9U;digit++){
		char label[2]={(char)('0'+digit),0};
		settings_add_button(NULL,label,settings_pin_digit,(void*)(uintptr_t)digit);
	}
	settings_add_button(NULL,"0",settings_pin_digit,NULL);
	settings_add_button(NULL,gui_i18n_tr("Backspace"),settings_pin_backspace,NULL);
	settings_add_button(
		NULL,gui_i18n_tr(
			settings_main.pin.stage==SETTINGS_PIN_STAGE_CONFIRM?"Save PIN":"Continue"
		),settings_pin_submit,NULL
	);
	settings_add_button(NULL,gui_i18n_tr("Cancel"),settings_cancel_pin,NULL);
}

static const char*settings_cutout_stage_text(settings_cutout_stage stage){
	switch(stage){
	case SETTINGS_CUTOUT_STAGE_X:return gui_i18n_tr("Cutout X position");
	case SETTINGS_CUTOUT_STAGE_Y:return gui_i18n_tr("Cutout Y position");
	case SETTINGS_CUTOUT_STAGE_WIDTH:return gui_i18n_tr("Cutout width");
	case SETTINGS_CUTOUT_STAGE_HEIGHT:return gui_i18n_tr("Cutout height");
	default:return gui_i18n_tr("Configure cutout");
	}
}

static const char*settings_cutout_feedback_text(settings_cutout_feedback feedback){
	switch(feedback){
	case SETTINGS_CUTOUT_FEEDBACK_REQUIRED:return gui_i18n_tr("A number is required");
	case SETTINGS_CUTOUT_FEEDBACK_RANGE:return gui_i18n_tr("Value is out of range");
	default:return NULL;
	}
}

static void settings_page_cutout(void*user){
	char value[64];
	const char*feedback;
	(void)user;
	settings_reset_rows();
	settings_main.row_top=4;
	feedback=settings_cutout_feedback_text(settings_main.cutout.feedback);
	if(feedback)settings_add_button(NULL,feedback,NULL,NULL);
	snprintf(
		value,sizeof(value),"%s: %s",
		settings_cutout_stage_text(settings_main.cutout.stage),settings_main.cutout.input
	);
	settings_add_button(NULL,value,NULL,NULL);
	for(unsigned digit=1;digit<=9U;digit++){
		char label[2]={(char)('0'+digit),0};
		settings_add_button(NULL,label,settings_cutout_digit,(void*)(uintptr_t)digit);
	}
	settings_add_button(NULL,"0",settings_cutout_digit,NULL);
	if(settings_cutout_entry_signed(&settings_main.cutout))
		settings_add_button(NULL,gui_i18n_tr("Change sign"),settings_cutout_sign,NULL);
	settings_add_button(NULL,gui_i18n_tr("Backspace"),settings_cutout_backspace,NULL);
	settings_add_button(
		NULL,gui_i18n_tr(
			settings_main.cutout.stage==SETTINGS_CUTOUT_STAGE_HEIGHT?"Apply":"Continue"
		),settings_cutout_submit,NULL
	);
	settings_add_button(NULL,gui_i18n_tr("Cancel"),settings_cancel_cutout,NULL);
}

static bool settings_pin_key_digit(uint16_t code,unsigned*digit){
	if(code>=KEY_1&&code<=KEY_0){
		*digit=code==KEY_0?0U:(unsigned)(code-KEY_1+1U);
		return true;
	}
	switch(code){
	case KEY_KP0:*digit=0;return true;
	case KEY_KP1:*digit=1;return true;
	case KEY_KP2:*digit=2;return true;
	case KEY_KP3:*digit=3;return true;
	case KEY_KP4:*digit=4;return true;
	case KEY_KP5:*digit=5;return true;
	case KEY_KP6:*digit=6;return true;
	case KEY_KP7:*digit=7;return true;
	case KEY_KP8:*digit=8;return true;
	case KEY_KP9:*digit=9;return true;
	default:return false;
	}
}

static int settings_menu_key(uint16_t code,int32_t value){
	if(value!=1&&value!=2)return AUX_LV_APP_EVENT_NONE;
	switch(code){
	case KEY_UP:case KEY_LEFT:
		return settings_move_focus(false)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_DOWN:case KEY_RIGHT:case KEY_TAB:
		return settings_move_focus(true)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_HOME:
		return settings_focus_edge(false)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_END:
		return settings_focus_edge(true)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_PAGEUP:
		return settings_scroll_page(false)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_PAGEDOWN:
		return settings_scroll_page(true)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_ENTER:case KEY_KPENTER:case KEY_SPACE:
		if(value==1&&settings_activate_focus())return AUX_LV_APP_EVENT_REDRAW;
		return AUX_LV_APP_EVENT_NONE;
	case KEY_ESC:
		if(value!=1)return AUX_LV_APP_EVENT_NONE;
		if(settings_main.menu.count&&settings_main.menu.rows[0].action==settings_back){
			settings_back(NULL);
			return AUX_LV_APP_EVENT_REDRAW;
		}
		return AUX_LV_APP_EVENT_QUIT;
	default:return AUX_LV_APP_EVENT_NONE;
	}
}

static int settings_event(const struct window_event*event,void*opaque){
	unsigned digit;
	bool information_redraw=false;
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW||event->type==WINDOW_EVENT_POINTER_LEAVE||
		event->type==WINDOW_EVENT_POINTER_CANCEL)
		gui_scroll_axis_input_reset(&settings_main.wheel_input);
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)settings_main.window_id=event->window_id;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:case WINDOW_EVENT_TOUCH_CANCEL:
		{
			int result=settings_live_information_observe(&settings_main.information,event);
			if(result<0)return -1;
			information_redraw=result>0;
		}
		break;
	default:break;
	}
	if(event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP||event->type==WINDOW_EVENT_TOUCH_CANCEL){
		int result=settings_touch_scroll(event);
		if(result)return settings_event_redraw(result,information_redraw);
	}
	if(event->type==WINDOW_EVENT_POINTER_AXIS&&event->input.input_value&&
		(!event->input.input_type||event->input.input_type==EV_REL)&&
		(event->input.input_code==REL_WHEEL||event->input.input_code==REL_WHEEL_HI_RES)){
		if(settings_pin_entry_active(&settings_main.pin)||
			settings_cutout_entry_active(&settings_main.cutout)){
			gui_scroll_axis_input_reset(&settings_main.wheel_input);
			return information_redraw?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
		}
		int steps=gui_scroll_axis_input_steps(
			&settings_main.wheel_input,event->input.input_code,event->input.input_value
		);
		int rows=steps==INT_MIN?INT_MAX:-steps;
		if(!steps)
			return information_redraw?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
		return settings_event_redraw(settings_row_menu_scroll(
			&settings_main.menu,rows,settings_visible_rows()
		)?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE,information_redraw);
	}
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		settings_main.focused=true;
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		settings_main.focused=false;
		gui_scroll_axis_input_reset(&settings_main.wheel_input);
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_DESTROYED:
		settings_main.focused=false;
		gui_scroll_axis_input_reset(&settings_main.wheel_input);
		settings_pin_entry_cancel(&settings_main.pin);
		settings_cutout_entry_cancel(&settings_main.cutout);
		settings_sync_ime();
		return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_KEYBOARD_KEY:break;
	default:return information_redraw?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	}
	if(event->input.input_type!=EV_KEY||!event->input.input_value)
		return information_redraw?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	if(!settings_main.focused)
		return information_redraw?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	if(!settings_pin_entry_active(&settings_main.pin)&&
		!settings_cutout_entry_active(&settings_main.cutout))
		return settings_event_redraw(
			settings_menu_key(event->input.input_code,event->input.input_value),
			information_redraw
		);
	if(event->input.input_value==1&&event->input.input_code==KEY_ESC){
		if(settings_pin_entry_active(&settings_main.pin))settings_cancel_pin(NULL);
		else settings_cancel_cutout(NULL);
		return AUX_LV_APP_EVENT_REDRAW;
	}
	if(settings_cutout_entry_active(&settings_main.cutout)){
		if(event->input.input_code==KEY_BACKSPACE){
			settings_cutout_backspace(NULL);
			return AUX_LV_APP_EVENT_REDRAW;
		}
		if(event->input.input_value==1&&
			(event->input.input_code==KEY_MINUS||event->input.input_code==KEY_KPMINUS)&&
			settings_cutout_entry_signed(&settings_main.cutout)){
			settings_cutout_sign(NULL);
			return AUX_LV_APP_EVENT_REDRAW;
		}
		if(event->input.input_value==1&&
			(event->input.input_code==KEY_ENTER||event->input.input_code==KEY_KPENTER)){
			settings_cutout_submit(NULL);
			return AUX_LV_APP_EVENT_REDRAW;
		}
		if(settings_pin_key_digit(event->input.input_code,&digit)){
			settings_cutout_digit((void*)(uintptr_t)digit);
			return AUX_LV_APP_EVENT_REDRAW;
		}
			return settings_menu_key(event->input.input_code,event->input.input_value);
	}
	if(event->input.input_code==KEY_BACKSPACE){
		settings_pin_backspace(NULL);
		return AUX_LV_APP_EVENT_REDRAW;
	}
	if(event->input.input_value==1&&
		(event->input.input_code==KEY_ENTER||event->input.input_code==KEY_KPENTER)){
		settings_pin_submit(NULL);
		return AUX_LV_APP_EVENT_REDRAW;
	}
	if(settings_pin_key_digit(event->input.input_code,&digit)){
		settings_pin_digit((void*)(uintptr_t)digit);
		return AUX_LV_APP_EVENT_REDRAW;
	}
	return settings_menu_key(event->input.input_code,event->input.input_value);
}

static void settings_page_about(void*user){
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("AuxiliaryOS Settings"),NULL,NULL
	);
	settings_add_button(
		NULL,gui_i18n_tr("Mobile + desktop shell prefs"),NULL,NULL
	);
}

static void settings_page_datetime(void*user);

static void settings_shift_time(void*user){
	settings_main.status[0]=0;
	if(settings_datetime_shift((int64_t)(intptr_t)user)<0)settings_status_error("Set time",errno);
	settings_page_datetime(NULL);
}

static void settings_set_zone(void*user){
	settings_main.status[0]=0;
	if(settings_datetime_set_zone(SETTINGS_DATETIME_TZ_PATH,(int32_t)(intptr_t)user)<0)
		settings_status_error("Set time zone",errno);
	settings_page_datetime(NULL);
}

static void settings_page_timezone(void*user){
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX],text[64];
	int32_t current=0;
	bool known=settings_datetime_current_zone(&current)==0;
	size_t selected=0;
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_page_datetime,NULL);
	for(size_t index=0;index<settings_datetime_zone_count();index++){
		int32_t minutes=settings_datetime_zone_at(index);
		settings_datetime_zone_label(minutes,label,sizeof(label));
		if(known&&minutes==current){
			snprintf(text,sizeof(text),"%s (%s)",label,gui_i18n_tr("Selected"));
			selected=settings_main.menu.count;
		}else snprintf(text,sizeof(text),"%s",label);
		settings_add_button(NULL,text,settings_set_zone,(void*)(intptr_t)minutes);
	}
	/* Open the long list where the zone in use is. */
	if(selected&&settings_row_menu_focus(&settings_main.menu,selected))settings_follow_focus();
}

static void settings_page_datetime(void*user){
	static const struct{const char*label;int64_t seconds;}steps[]={
		{"-1 day",-86400},{"+1 day",86400},
		{"-1 hour",-3600},{"+1 hour",3600},
		{"-1 minute",-60},{"+1 minute",60},
	};
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX],text[96];
	time_t now=time(NULL);
	struct tm local;
	int32_t zone=0;
	(void)user;
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Back"),settings_back,NULL);
	if(settings_main.status[0])settings_add_button(NULL,settings_main.status,NULL,NULL);
	if(localtime_r(&now,&local)&&strftime(text,sizeof(text),"%Y-%m-%d %H:%M",&local))
		settings_add_button(NULL,text,settings_page_datetime,NULL);
	if(settings_datetime_current_zone(&zone)==0){
		settings_datetime_zone_label(zone,label,sizeof(label));
		snprintf(text,sizeof(text),"%s: %s",gui_i18n_tr("Time zone"),label);
		settings_add_button(NULL,text,settings_page_timezone,NULL);
	}
	for(size_t index=0;index<sizeof(steps)/sizeof(steps[0]);index++)
		settings_add_button(NULL,gui_i18n_tr(steps[index].label),settings_shift_time,(void*)(intptr_t)steps[index].seconds);
}

static void settings_datetime_summary(char*text,size_t size){
	char clock[16]="--:--",zone[SETTINGS_DATETIME_ZONE_TEXT_MAX]="";
	time_t now=time(NULL);
	struct tm local;
	int32_t minutes;
	if(localtime_r(&now,&local))(void)strftime(clock,sizeof(clock),"%H:%M",&local);
	if(settings_datetime_current_zone(&minutes)==0)settings_datetime_zone_label(minutes,zone,sizeof(zone));
	snprintf(text,size,"%s (%s, %s)",gui_i18n_tr("Date & time"),clock,zone);
}

static void settings_show_home(void){
	char line[96];
	settings_reset_rows();
	settings_add_button(NULL,gui_i18n_tr("Settings"),NULL,NULL);
	if(settings_main.status[0])
		settings_add_button(NULL,settings_main.status,NULL,NULL);
	snprintf(
		line,sizeof(line),"%s (%s, dpi %u)",
		gui_i18n_tr("Display"),
		shell_prefs_mode_name(settings_main.prefs.mode),
		(unsigned)settings_effective_dpi()
	);
	settings_add_button(NULL,line,settings_page_display,NULL);
	snprintf(
		line,sizeof(line),"%s (%s)",
		gui_i18n_tr("Theme"),
		shell_prefs_theme_name(settings_main.prefs.theme)
	);
	settings_add_button(NULL,line,settings_page_theme,NULL);
	snprintf(
		line,sizeof(line),"%s (%s)",
		gui_i18n_tr("Wallpaper"),
		settings_wallpaper_label(settings_main.prefs.wallpaper)
	);
	settings_add_button(NULL,line,settings_page_wallpaper,NULL);
	snprintf(
		line,sizeof(line),"%s (%s)",
		gui_i18n_tr("Navigation"),
		shell_prefs_nav_name(settings_main.prefs.nav)
	);
	settings_add_button(NULL,line,settings_page_nav,NULL);
	snprintf(
		line,sizeof(line),"%s (%s)",
		gui_i18n_tr("Language"),
		gui_i18n_locale_label(settings_main.prefs.language)
	);
	settings_add_button(NULL,line,settings_page_language,NULL);
	settings_datetime_summary(line,sizeof(line));
	settings_add_button(NULL,line,settings_page_datetime,NULL);
	settings_add_button(NULL,gui_i18n_tr("Lock"),settings_page_lock,NULL);
	settings_add_button(
		NULL,gui_i18n_tr("Input devices"),settings_live_information_show_input,
		&settings_main.information
	);
	settings_add_button(
		NULL,gui_i18n_tr("Network"),settings_live_information_show_network,
		&settings_main.information
	);
	settings_add_button(
		NULL,gui_i18n_tr("System"),settings_live_information_show_system,
		&settings_main.information
	);
	settings_add_button(NULL,gui_i18n_tr("About"),settings_page_about,NULL);
}

static void settings_build(lv_obj_t*screen,void*opaque){
	gui_theme palette;
	(void)opaque;
	settings_palette(&palette);
	settings_main.screen=screen;
	lv_obj_set_style_bg_color(screen,settings_color(palette.background),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_clear_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	if(settings_pin_entry_active(&settings_main.pin))settings_page_pin(NULL);
	else if(settings_cutout_entry_active(&settings_main.cutout))settings_page_cutout(NULL);
	else settings_show_home();
}

static void usage(const char*name){
	printf(
		"Usage: %s [--display INDEX] [--socket PATH] [--once] [--help]\n",
		name
	);
}

static int parse_u(const char*text,unsigned max,unsigned*out){
	char*end;unsigned long v;
	if(!text||!*text||*text=='-')return -1;
	errno=0;v=strtoul(text,&end,10);
	if(errno||end==text||*end||v>max)return -1;
	*out=(unsigned)v;return 0;
}

int main(int argc,char**argv){
	enum{OPT_ONCE=256};
	static const struct option opts[]={
		{"display",required_argument,NULL,'d'},
		{"socket",required_argument,NULL,'s'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=SETTINGS_WINDOW_WIDTH,.height=SETTINGS_WINDOW_HEIGHT,.title="Settings",
		.build=settings_build,
		.blit=settings_blit,
		.click=settings_click,
		.event=settings_event,
	};
	const char*socket_override=NULL;
	int opt,rc;
	shell_prefs_init(&settings_main.prefs);
	settings_row_menu_init(&settings_main.menu);
	settings_main.window_id=WINDOW_UAPI_ID_AUTO;
	if(settings_live_information_init(
		&settings_main.information,&settings_main.menu,&settings_posix_backend,
		settings_reset_rows_callback,NULL,settings_back,NULL
	)<0){
		fprintf(stderr,"settings: information model: %s\n",strerror(errno));
		return 1;
	}
	if(shell_prefs_load(&settings_main.prefs,NULL)<0)
		settings_status_error("Load settings",errno);
	gui_i18n_init_from_prefs(&settings_main.prefs);
	host.dpi=settings_main.prefs.dpi;
	while((opt=getopt_long(argc,argv,"d:s:h",opts,NULL))!=-1)switch(opt){
	case 'd':if(parse_u(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){usage(argv[0]);return 2;}break;
	case 's':if(!optarg[0]){usage(argv[0]);return 2;}socket_override=optarg;break;
	case OPT_ONCE:host.once=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	if(settings_preferences_wm_socket(
		host.output,socket_override,settings_main.socket_path,
		sizeof(settings_main.socket_path)
	)<0){fprintf(stderr,"settings: socket path: %s\n",strerror(errno));return 2;}
	settings_main.output=host.output;
	if(gui_window_output_dpi(host.output,&settings_main.output_dpi)<0)settings_main.output_dpi=0;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		struct window_ioctl_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(SETTINGS_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(SETTINGS_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(settings_main.ime_visible){
		(void)gui_wm_client_ime_hide(settings_main.socket_path);
		settings_main.ime_visible=false;
	}
	settings_pin_entry_cancel(&settings_main.pin);
	settings_cutout_entry_cancel(&settings_main.cutout);
	settings_row_menu_destroy(&settings_main.menu);
	settings_live_information_destroy(&settings_main.information);
	if(rc<0){fprintf(stderr,"settings: %s\n",strerror(errno));return 1;}
	return rc;
}
