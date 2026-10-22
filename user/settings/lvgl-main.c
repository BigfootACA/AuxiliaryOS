/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include"menu.h"
#include"live-information.h"
#include"datetime.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/session.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/un.h>
#include<time.h>
#include<unistd.h>

/* FontAwesome glyphs the LVGL symbol set has no name for. */
#define SETTINGS_ICON_GLOBE "\xEF\x82\xAC"
#define SETTINGS_ICON_CLOCK "\xEF\x80\x97"
#define SETTINGS_ICON_LOCK "\xEF\x80\xA3"
#define SETTINGS_ICON_INFO "\xEF\x81\x9A"
#define SETTINGS_ICON_DESKTOP "\xEF\x84\x88"

typedef enum settings_view_id{
	SETTINGS_VIEW_HOME,
	SETTINGS_VIEW_THEME,
	SETTINGS_VIEW_WALLPAPER,
	SETTINGS_VIEW_DISPLAY,
	SETTINGS_VIEW_NAV,
	SETTINGS_VIEW_LANGUAGE,
	SETTINGS_VIEW_DATETIME,
	SETTINGS_VIEW_TIMEZONE,
	SETTINGS_VIEW_LOCK,
	SETTINGS_VIEW_PIN,
	SETTINGS_VIEW_CUTOUT,
	SETTINGS_VIEW_INPUT,
	SETTINGS_VIEW_NETWORK,
	SETTINGS_VIEW_SYSTEM,
	SETTINGS_VIEW_ABOUT,
	SETTINGS_VIEW_COUNT,
}settings_view_id;

/* What a choice row stores: the page's setter receives the row's value. */
typedef void(*settings_choose_fn)(uintptr_t value);

typedef struct settings_ctx{
	shell_prefs prefs;
	settings_live_information information;
	lv_obj_t*screen;
	/* The scrolling body of the page on screen, to keep its place on a redraw. */
	lv_obj_t*content;
	lv_obj_t*clock_label;
	settings_view_id page;
	settings_view_id shown;
	settings_view_id back;
	settings_choose_fn choose;
	char socket_path[UNIX_PATH_MAX];
	char status[128];
	settings_pin_entry pin;
	settings_cutout_entry cutout;
	/* Rows the live information pages describe themselves with. */
	settings_menu menu;
	uint32_t window_id;
	unsigned output;
	/* Density the output reports, 0 when unknown; shown and stepped from when dpi is automatic. */
	uint32_t output_dpi;
	bool focused;
	bool ime_visible;
	bool render_pending;
}settings_ctx;

static settings_ctx settings_main;

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define SETTINGS_WINDOW_WIDTH 480U
#define SETTINGS_WINDOW_HEIGHT 560U

static int settings_save(void*opaque,const shell_prefs*prefs){
	(void)opaque;
	return shell_prefs_save(prefs,NULL);
}

/* The session tells every program, the manager too; without one, the manager is asked itself. */
static int settings_notify(void*opaque){
	(void)opaque;
	if(gui_session_prefs_saved()==0)return 0;
	return gui_wm_client_reload_prefs(settings_main.socket_path);
}

static const settings_preferences_ops settings_preferences={
	.save=settings_save,
	.notify=settings_notify,
};

/* The page shows the change itself; only a save or reload that failed leaves a status. */
static int settings_save_notify(const shell_prefs*previous){
	int result=settings_preferences_commit(
		&settings_main.prefs,previous,&settings_preferences,NULL,
		settings_main.status,sizeof(settings_main.status)
	);
	if(result==0)settings_main.status[0]=0;
	return result;
}

static void settings_status_error(const char*operation,int error){
	snprintf(
		settings_main.status,sizeof(settings_main.status),"%s failed: %s",
		operation,strerror(error?:EIO)
	);
}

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

static void settings_render_async(void*unused);

/*
 * Pages are rebuilt from the model after every change. The rebuild waits for
 * the next timer pass, because the change usually comes from an event of an
 * object the rebuild deletes.
 */
static void settings_open(settings_view_id page){
	settings_main.page=page;
	if(settings_main.render_pending)return;
	settings_main.render_pending=true;
	lv_async_call(settings_render_async,NULL);
}

/* A move the user asked for: an old error does not follow them to the next page. */
static void settings_go(settings_view_id page){
	settings_main.status[0]=0;
	settings_open(page);
}

static void settings_go_back(void){
	if(settings_pin_entry_active(&settings_main.pin))settings_pin_entry_cancel(&settings_main.pin);
	if(settings_cutout_entry_active(&settings_main.cutout))
		settings_cutout_entry_cancel(&settings_main.cutout);
	settings_go(settings_main.back);
}

/* The information model calls these with its own rows; the pages draw them. */
static void settings_back(void*user){
	(void)user;
	settings_go(SETTINGS_VIEW_HOME);
}

static void settings_reset_rows(void*user){
	(void)user;
	settings_row_menu_reset(&settings_main.menu);
}

static void settings_go_clicked(lv_event_t*event){
	settings_go((settings_view_id)(uintptr_t)lv_event_get_user_data(event));
}

static void settings_back_clicked(lv_event_t*event){
	(void)event;
	settings_go_back();
}

static void settings_choice_clicked(lv_event_t*event){
	if(settings_main.choose)settings_main.choose((uintptr_t)lv_event_get_user_data(event));
}

static void settings_redraw_clicked(lv_event_t*event){
	(void)event;
	settings_open(settings_main.page);
}

/* The app bar, a status line when the last change failed, and the scrolling body. */
static lv_obj_t*settings_page_begin(lv_obj_t*root,const char*title,settings_view_id back){
	bool home=settings_main.page==SETTINGS_VIEW_HOME;
	lv_obj_t*bar=aux_m3_app_bar(root,home?NULL:LV_SYMBOL_LEFT,title);
	lv_obj_t*navigation=aux_m3_app_bar_navigation(bar);
	settings_main.back=back;
	if(navigation)lv_obj_add_event_cb(navigation,settings_back_clicked,LV_EVENT_CLICKED,NULL);
	settings_main.content=aux_m3_page(root);
	if(settings_main.status[0]){
		const aux_m3_scheme*scheme=aux_m3_scheme_current();
		lv_obj_t*card=aux_m3_card(settings_main.content,AUX_M3_CARD_FILLED);
		lv_obj_t*text;
		lv_obj_set_style_bg_color(card,scheme->error_container,0);
		lv_obj_set_style_text_color(card,scheme->on_error_container,0);
		text=aux_m3_text(card,AUX_M3_TEXT_BODY_SMALL,settings_main.status);
		lv_obj_set_width(text,LV_PCT(100));
	}
	return settings_main.content;
}

static lv_obj_t*settings_link(
	lv_obj_t*list,const char*icon,const char*headline,const char*supporting,settings_view_id page
){
	lv_obj_t*item=aux_m3_list_item(list,icon,headline,supporting);
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_go_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)page);
	return item;
}

/* One row of a single choice: the chosen one is marked and carries a check. */
static lv_obj_t*settings_choice(lv_obj_t*list,const char*label,uintptr_t value,bool selected){
	lv_obj_t*item=aux_m3_list_item(list,NULL,label,NULL);
	lv_obj_t*mark=aux_m3_text(aux_m3_list_item_trailing(item),AUX_M3_TEXT_BODY,LV_SYMBOL_OK);
	aux_m3_list_item_set_selected(item,selected);
	if(!selected)lv_obj_add_flag(mark,LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(item,settings_choice_clicked,LV_EVENT_CLICKED,(void*)value);
	return item;
}

/* A row whose own buttons act, so the row itself takes no taps. */
static lv_obj_t*settings_static_item(lv_obj_t*list,const char*icon,const char*headline,const char*supporting){
	lv_obj_t*item=aux_m3_list_item(list,icon,headline,supporting);
	lv_obj_remove_flag(item,LV_OBJ_FLAG_CLICKABLE);
	lv_group_remove_obj(item);
	return item;
}

static lv_obj_t*settings_step_button(lv_obj_t*item,const char*icon,lv_event_cb_t callback,void*user){
	lv_obj_t*button=aux_m3_button(aux_m3_list_item_trailing(item),AUX_M3_BUTTON_ICON,icon,NULL);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,user);
	return button;
}

/* The density in use: an automatic dpi resolves to the output's report. */
static uint32_t settings_effective_dpi(void){
	return shell_prefs_resolve_dpi(settings_main.prefs.dpi,settings_main.output_dpi);
}

static const char*settings_mode_label(shell_prefs_mode mode){
	switch(mode){
	case SHELL_PREFS_MODE_DESKTOP:return gui_i18n_tr("Mode: Desktop");
	case SHELL_PREFS_MODE_MOBILE:return gui_i18n_tr("Mode: Mobile");
	default:return gui_i18n_tr("Mode: Auto");
	}
}

static const char*settings_theme_label(shell_prefs_theme theme){
	switch(theme){
	case SHELL_PREFS_THEME_LIGHT:return gui_i18n_tr("Light");
	case SHELL_PREFS_THEME_HIGH_CONTRAST:return gui_i18n_tr("High contrast");
	default:return gui_i18n_tr("Dark");
	}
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

static const char*settings_nav_label(shell_prefs_nav nav){
	return gui_i18n_tr(nav==SHELL_PREFS_NAV_GESTURES?"Fullscreen gestures":"Bottom buttons");
}

static void settings_commit(const shell_prefs*previous){
	(void)settings_save_notify(previous);
	settings_open(settings_main.page);
}

static void settings_choose_mode(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.mode=(shell_prefs_mode)value;
	settings_commit(&previous);
}

static void settings_choose_theme(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.theme=(shell_prefs_theme)value;
	settings_commit(&previous);
}

static void settings_choose_wallpaper(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.wallpaper=(shell_prefs_wallpaper)value;
	settings_commit(&previous);
}

static void settings_choose_nav(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.nav=(shell_prefs_nav)value;
	settings_commit(&previous);
}

static void settings_choose_language(uintptr_t value){
	const gui_i18n_locale_info*locale=gui_i18n_locale_at((size_t)value);
	shell_prefs previous=settings_main.prefs;
	size_t length;
	if(!locale||!locale->code||!locale->code[0])return;
	length=strlen(locale->code);
	if(length>=sizeof(settings_main.prefs.language))return;
	memcpy(settings_main.prefs.language,locale->code,length+1U);
	(void)gui_i18n_set_locale(locale->code);
	if(settings_save_notify(&previous)<0)
		(void)gui_i18n_set_locale(settings_main.prefs.language);
	settings_open(settings_main.page);
}

static void settings_choose_idle_lock(uintptr_t value){
	uint32_t seconds=(uint32_t)value;
	shell_prefs previous=settings_main.prefs;
	if(!settings_preferences_idle_lock_option_for_seconds(seconds)){
		settings_status_error("Lock timeout",EINVAL);
		settings_open(settings_main.page);
		return;
	}
	if(seconds==settings_main.prefs.idle_lock_sec)return;
	settings_main.prefs.idle_lock_sec=seconds;
	settings_commit(&previous);
}

static void settings_choose_zone(uintptr_t value){
	settings_main.status[0]=0;
	if(settings_datetime_set_zone(SETTINGS_DATETIME_TZ_PATH,(int32_t)(intptr_t)value)<0)
		settings_status_error("Set time zone",errno);
	settings_open(settings_main.page);
}

static void settings_dpi_step(lv_event_t*event){
	bool increase=lv_event_get_user_data(event)!=NULL;
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.dpi=settings_preferences_step_dpi(settings_effective_dpi(),increase);
	if(settings_main.prefs.dpi==previous.dpi)return;
	settings_commit(&previous);
}

static void settings_clear_cutout(lv_event_t*event){
	shell_prefs previous=settings_main.prefs;
	(void)event;
	settings_main.prefs.cutout_x=0;
	settings_main.prefs.cutout_y=0;
	settings_main.prefs.cutout_w=0;
	settings_main.prefs.cutout_h=0;
	settings_commit(&previous);
}

static void settings_edit_cutout(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	settings_cutout_entry_begin(&settings_main.cutout,&settings_main.prefs);
	settings_open(SETTINGS_VIEW_CUTOUT);
}

static void settings_lock_toggled(lv_event_t*event){
	lv_obj_t*control=lv_event_get_target(event);
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.lock_enabled=lv_obj_has_state(control,LV_STATE_CHECKED);
	if(settings_main.prefs.lock_enabled==previous.lock_enabled)return;
	settings_commit(&previous);
}

static void settings_set_pin(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	settings_pin_entry_begin(&settings_main.pin);
	settings_open(SETTINGS_VIEW_PIN);
}

static void settings_clear_pin(lv_event_t*event){
	shell_prefs previous=settings_main.prefs;
	(void)event;
	settings_main.prefs.lock_pin_hash[0]=0;
	settings_commit(&previous);
}

static void settings_shift_time(lv_event_t*event){
	settings_main.status[0]=0;
	if(settings_datetime_shift((int64_t)(intptr_t)lv_event_get_user_data(event))<0)
		settings_status_error("Set time",errno);
	settings_open(settings_main.page);
}

static void settings_pin_digit(unsigned digit){
	if(settings_pin_entry_digit(&settings_main.pin,digit)>0)settings_open(SETTINGS_VIEW_PIN);
}

static void settings_pin_backspace(void){
	if(settings_pin_entry_backspace(&settings_main.pin)>=0)settings_open(SETTINGS_VIEW_PIN);
}

static void settings_pin_submit(void){
	char pin[SETTINGS_PIN_MAX_LENGTH+1U]={0};
	shell_prefs previous=settings_main.prefs;
	int result,saved;
	result=settings_pin_entry_submit(&settings_main.pin,pin,sizeof(pin));
	if(result<0){
		settings_status_error("PIN",errno);
		settings_open(SETTINGS_VIEW_PIN);
		return;
	}
	if(result!=SETTINGS_PIN_SUBMIT_COMPLETE){
		settings_open(SETTINGS_VIEW_PIN);
		return;
	}
	if(settings_preferences_set_pin(&settings_main.prefs,pin)<0){
		saved=errno?:EIO;
		memset(pin,0,sizeof(pin));
		settings_main.prefs=previous;
		settings_status_error("PIN",saved);
		errno=saved;
		settings_open(SETTINGS_VIEW_LOCK);
		return;
	}
	memset(pin,0,sizeof(pin));
	(void)settings_save_notify(&previous);
	settings_open(SETTINGS_VIEW_LOCK);
}

static void settings_cutout_digit(unsigned digit){
	if(settings_cutout_entry_digit(&settings_main.cutout,digit)>0)settings_open(SETTINGS_VIEW_CUTOUT);
}

static void settings_cutout_sign(void){
	if(settings_cutout_entry_toggle_sign(&settings_main.cutout)>0)settings_open(SETTINGS_VIEW_CUTOUT);
}

static void settings_cutout_backspace(void){
	if(settings_cutout_entry_backspace(&settings_main.cutout)>=0)settings_open(SETTINGS_VIEW_CUTOUT);
}

static void settings_cutout_submit(void){
	shell_prefs previous=settings_main.prefs;
	int result=settings_cutout_entry_submit(&settings_main.cutout,&settings_main.prefs);
	if(result<0){
		settings_status_error("Cutout",errno);
		settings_open(SETTINGS_VIEW_CUTOUT);
		return;
	}
	if(result!=SETTINGS_CUTOUT_SUBMIT_COMPLETE){
		settings_open(SETTINGS_VIEW_CUTOUT);
		return;
	}
	(void)settings_save_notify(&previous);
	settings_open(SETTINGS_VIEW_DISPLAY);
}

/* Keypad keys: digits carry their value, the others one of these. */
enum{
	SETTINGS_KEY_BACKSPACE=10,
	SETTINGS_KEY_SIGN,
	SETTINGS_KEY_SUBMIT,
};

static void settings_key_clicked(lv_event_t*event){
	uintptr_t key=(uintptr_t)lv_event_get_user_data(event);
	bool pin=settings_main.page==SETTINGS_VIEW_PIN;
	if(key<10U){
		if(pin)settings_pin_digit((unsigned)key);
		else settings_cutout_digit((unsigned)key);
	}else if(key==SETTINGS_KEY_BACKSPACE){
		if(pin)settings_pin_backspace();
		else settings_cutout_backspace();
	}else if(key==SETTINGS_KEY_SIGN)settings_cutout_sign();
	else if(key==SETTINGS_KEY_SUBMIT){
		if(pin)settings_pin_submit();
		else settings_cutout_submit();
	}
}

static lv_obj_t*settings_key(lv_obj_t*grid,const char*label,uintptr_t key,uint8_t column,uint8_t row){
	lv_obj_t*button=aux_m3_button(grid,AUX_M3_BUTTON_TONAL,NULL,label);
	aux_m3_text_set_role(aux_m3_button_label(button),AUX_M3_TEXT_TITLE);
	lv_obj_set_grid_cell(button,LV_GRID_ALIGN_STRETCH,column,1,LV_GRID_ALIGN_STRETCH,row,1);
	lv_obj_add_event_cb(button,settings_key_clicked,LV_EVENT_CLICKED,(void*)key);
	/* The window's own key handler types digits; focus stays off the keypad. */
	lv_group_remove_obj(button);
	return button;
}

static void settings_keypad(lv_obj_t*parent,bool sign){
	static int32_t columns[]={LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_FR(1),LV_GRID_TEMPLATE_LAST};
	static int32_t rows[5];
	lv_obj_t*grid=lv_obj_create(parent);
	for(unsigned index=0;index<4U;index++)rows[index]=aux_m3_dp(52);
	rows[4]=LV_GRID_TEMPLATE_LAST;
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(grid,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_max_width(grid,aux_m3_dp(360),0);
	lv_obj_set_style_pad_gap(grid,aux_m3_dp(12),0);
	lv_obj_set_grid_dsc_array(grid,columns,rows);
	for(unsigned digit=1;digit<=9U;digit++){
		char label[2]={(char)('0'+digit),0};
		(void)settings_key(grid,label,digit,(uint8_t)((digit-1U)%3U),(uint8_t)((digit-1U)/3U));
	}
	(void)settings_key(grid,LV_SYMBOL_BACKSPACE,SETTINGS_KEY_BACKSPACE,0,3);
	(void)settings_key(grid,"0",0,1,3);
	if(sign)(void)settings_key(grid,"+/-",SETTINGS_KEY_SIGN,2,3);
}

/* Cancel and the step forward, at the end of an entry page. */
static void settings_entry_actions(lv_obj_t*parent,const char*submit){
	lv_obj_t*row=lv_obj_create(parent);
	lv_obj_t*button;
	lv_obj_remove_flag(row,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(row,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_max_width(row,aux_m3_dp(360),0);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row,aux_m3_dp(8),0);
	lv_obj_set_style_pad_top(row,aux_m3_dp(8),0);
	button=aux_m3_button(row,AUX_M3_BUTTON_TEXT,NULL,gui_i18n_tr("Cancel"));
	lv_obj_add_event_cb(button,settings_back_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_button(row,AUX_M3_BUTTON_FILLED,NULL,submit);
	lv_obj_add_event_cb(button,settings_key_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)SETTINGS_KEY_SUBMIT);
}

/* The value being typed, large, with what is wrong with it underneath. */
static void settings_entry_display(lv_obj_t*parent,const char*value,const char*feedback){
	lv_obj_t*card=aux_m3_card(parent,AUX_M3_CARD_FILLED);
	lv_obj_t*text;
	lv_obj_set_style_max_width(card,aux_m3_dp(360),0);
	lv_obj_set_flex_align(card,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_min_height(card,aux_m3_dp(88),0);
	text=aux_m3_text(card,AUX_M3_TEXT_HEADLINE,value);
	if(!value||!value[0]){
		lv_label_set_text(text,"-");
		aux_m3_text_set_variant(text);
	}
	if(feedback){
		text=aux_m3_text(card,AUX_M3_TEXT_BODY_SMALL,feedback);
		lv_obj_set_style_text_color(text,aux_m3_scheme_current()->error,0);
	}
}

static void settings_page_home(lv_obj_t*root){
	char line[96],clock[16]="--:--",zone[SETTINGS_DATETIME_ZONE_TEXT_MAX]="";
	time_t now=time(NULL);
	struct tm local;
	int32_t minutes;
	lv_obj_t*page=settings_page_begin(root,gui_i18n_tr("Settings"),SETTINGS_VIEW_HOME);
	lv_obj_t*list;
	(void)aux_m3_section(page,gui_i18n_tr("Display"));
	list=aux_m3_list(page);
	(void)settings_link(
		list,LV_SYMBOL_TINT,gui_i18n_tr("Theme"),
		settings_theme_label(settings_main.prefs.theme),SETTINGS_VIEW_THEME
	);
	(void)settings_link(
		list,LV_SYMBOL_IMAGE,gui_i18n_tr("Wallpaper"),
		settings_wallpaper_label(settings_main.prefs.wallpaper),SETTINGS_VIEW_WALLPAPER
	);
	snprintf(
		line,sizeof(line),"%s, %u dpi",settings_mode_label(settings_main.prefs.mode),
		(unsigned)settings_effective_dpi()
	);
	(void)settings_link(list,SETTINGS_ICON_DESKTOP,gui_i18n_tr("Display"),line,SETTINGS_VIEW_DISPLAY);
	(void)settings_link(
		list,LV_SYMBOL_HOME,gui_i18n_tr("Navigation"),
		settings_nav_label(settings_main.prefs.nav),SETTINGS_VIEW_NAV
	);
	(void)aux_m3_section(page,gui_i18n_tr("System"));
	list=aux_m3_list(page);
	(void)settings_link(
		list,SETTINGS_ICON_GLOBE,gui_i18n_tr("Language"),
		gui_i18n_locale_label(settings_main.prefs.language),SETTINGS_VIEW_LANGUAGE
	);
	if(localtime_r(&now,&local))(void)strftime(clock,sizeof(clock),"%H:%M",&local);
	if(settings_datetime_current_zone(&minutes)==0)settings_datetime_zone_label(minutes,zone,sizeof(zone));
	snprintf(line,sizeof(line),"%s, %s",clock,zone);
	(void)settings_link(list,SETTINGS_ICON_CLOCK,gui_i18n_tr("Date & time"),line,SETTINGS_VIEW_DATETIME);
	(void)settings_link(
		list,SETTINGS_ICON_LOCK,gui_i18n_tr("Lock"),
		gui_i18n_tr(settings_main.prefs.lock_enabled?"Lock enabled":"Lock disabled"),SETTINGS_VIEW_LOCK
	);
	(void)aux_m3_section(page,gui_i18n_tr("Device"));
	list=aux_m3_list(page);
	(void)settings_link(list,LV_SYMBOL_KEYBOARD,gui_i18n_tr("Input devices"),NULL,SETTINGS_VIEW_INPUT);
	(void)settings_link(list,LV_SYMBOL_WIFI,gui_i18n_tr("Network"),NULL,SETTINGS_VIEW_NETWORK);
	(void)settings_link(list,LV_SYMBOL_SETTINGS,gui_i18n_tr("System"),NULL,SETTINGS_VIEW_SYSTEM);
	(void)settings_link(list,SETTINGS_ICON_INFO,gui_i18n_tr("About"),NULL,SETTINGS_VIEW_ABOUT);
}

static void settings_page_theme(lv_obj_t*root){
	static const shell_prefs_theme themes[]={
		SHELL_PREFS_THEME_DARK,SHELL_PREFS_THEME_LIGHT,SHELL_PREFS_THEME_HIGH_CONTRAST,
	};
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,gui_i18n_tr("Theme"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_theme;
	for(size_t index=0;index<sizeof(themes)/sizeof(themes[0]);index++)(void)settings_choice(
		list,settings_theme_label(themes[index]),themes[index],settings_main.prefs.theme==themes[index]
	);
}

static void settings_page_wallpaper(lv_obj_t*root){
	static const shell_prefs_wallpaper wallpapers[]={
		SHELL_PREFS_WALLPAPER_AUTO,SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_WALLPAPER_DUSK,
		SHELL_PREFS_WALLPAPER_MIST,SHELL_PREFS_WALLPAPER_SOLID,
	};
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,gui_i18n_tr("Wallpaper"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_wallpaper;
	for(size_t index=0;index<sizeof(wallpapers)/sizeof(wallpapers[0]);index++)(void)settings_choice(
		list,settings_wallpaper_label(wallpapers[index]),wallpapers[index],
		settings_main.prefs.wallpaper==wallpapers[index]
	);
}

static void settings_page_display(lv_obj_t*root){
	static const shell_prefs_mode modes[]={
		SHELL_PREFS_MODE_AUTO,SHELL_PREFS_MODE_DESKTOP,SHELL_PREFS_MODE_MOBILE,
	};
	char line[96];
	lv_obj_t*page=settings_page_begin(root,gui_i18n_tr("Display"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	lv_obj_t*item;
	settings_main.choose=settings_choose_mode;
	for(size_t index=0;index<sizeof(modes)/sizeof(modes[0]);index++)(void)settings_choice(
		list,settings_mode_label(modes[index]),modes[index],settings_main.prefs.mode==modes[index]
	);
	(void)aux_m3_section(page,"DPI");
	list=aux_m3_list(page);
	snprintf(
		line,sizeof(line),"%u dpi%s",(unsigned)settings_effective_dpi(),
		settings_main.prefs.dpi==SHELL_PREFS_DPI_AUTO?", auto":""
	);
	item=settings_static_item(list,NULL,line,NULL);
	(void)settings_step_button(item,LV_SYMBOL_MINUS,settings_dpi_step,NULL);
	(void)settings_step_button(item,LV_SYMBOL_PLUS,settings_dpi_step,(void*)1);
	(void)aux_m3_section(page,gui_i18n_tr("Configure cutout"));
	list=aux_m3_list(page);
	if(settings_main.prefs.cutout_w&&settings_main.prefs.cutout_h)snprintf(
		line,sizeof(line),"%d, %d  %ux%u",(int)settings_main.prefs.cutout_x,
		(int)settings_main.prefs.cutout_y,(unsigned)settings_main.prefs.cutout_w,
		(unsigned)settings_main.prefs.cutout_h
	);
	else line[0]=0;
	item=aux_m3_list_item(list,NULL,gui_i18n_tr("Configure cutout"),line[0]?line:NULL);
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_edit_cutout,LV_EVENT_CLICKED,NULL);
	if(line[0]){
		item=aux_m3_list_item(list,NULL,gui_i18n_tr("Clear cutout"),NULL);
		lv_obj_add_event_cb(item,settings_clear_cutout,LV_EVENT_CLICKED,NULL);
	}
}

static void settings_page_nav(lv_obj_t*root){
	static const shell_prefs_nav navs[]={SHELL_PREFS_NAV_BUTTONS,SHELL_PREFS_NAV_GESTURES};
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,gui_i18n_tr("Navigation"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_nav;
	for(size_t index=0;index<sizeof(navs)/sizeof(navs[0]);index++)(void)settings_choice(
		list,settings_nav_label(navs[index]),navs[index],settings_main.prefs.nav==navs[index]
	);
}

static void settings_page_language(lv_obj_t*root){
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,gui_i18n_tr("Language"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_language;
	for(size_t index=0;index<gui_i18n_locale_count();index++){
		const gui_i18n_locale_info*locale=gui_i18n_locale_at(index);
		if(!locale)continue;
		(void)settings_choice(
			list,locale->name,index,!strcmp(locale->code,settings_main.prefs.language)
		);
	}
}

static void settings_clock_update(lv_timer_t*timer){
	char text[32];
	time_t now=time(NULL);
	struct tm local;
	(void)timer;
	if(!settings_main.clock_label||!localtime_r(&now,&local))return;
	if(!strftime(text,sizeof(text),"%H:%M:%S",&local))return;
	if(strcmp(lv_label_get_text(settings_main.clock_label),text))
		lv_label_set_text(settings_main.clock_label,text);
}

static void settings_page_datetime(lv_obj_t*root){
	static const struct{const char*label;int64_t seconds;}steps[]={
		{"Day",86400},{"Hour",3600},{"Minute",60},
	};
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX],text[64];
	time_t now=time(NULL);
	struct tm local;
	int32_t zone=0;
	lv_obj_t*page=settings_page_begin(root,gui_i18n_tr("Date & time"),SETTINGS_VIEW_HOME);
	lv_obj_t*card=aux_m3_card(page,AUX_M3_CARD_FILLED);
	lv_obj_t*list,*item;
	bool known=settings_datetime_current_zone(&zone)==0;
	if(known)settings_datetime_zone_label(zone,label,sizeof(label));
	else label[0]=0;
	settings_main.clock_label=aux_m3_text(card,AUX_M3_TEXT_HEADLINE,"");
	settings_clock_update(NULL);
	if(localtime_r(&now,&local)&&strftime(text,sizeof(text),"%Y-%m-%d",&local))
		aux_m3_text_set_variant(aux_m3_text(card,AUX_M3_TEXT_BODY,text));
	list=aux_m3_list(page);
	if(known)(void)settings_link(list,SETTINGS_ICON_GLOBE,gui_i18n_tr("Time zone"),label,SETTINGS_VIEW_TIMEZONE);
	(void)aux_m3_section(page,gui_i18n_tr("Set time"));
	list=aux_m3_list(page);
	for(size_t index=0;index<sizeof(steps)/sizeof(steps[0]);index++){
		item=settings_static_item(list,NULL,gui_i18n_tr(steps[index].label),NULL);
		(void)settings_step_button(item,LV_SYMBOL_MINUS,settings_shift_time,(void*)(intptr_t)-steps[index].seconds);
		(void)settings_step_button(item,LV_SYMBOL_PLUS,settings_shift_time,(void*)(intptr_t)steps[index].seconds);
	}
}

static void settings_page_timezone(lv_obj_t*root){
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX];
	int32_t current=0;
	bool known=settings_datetime_current_zone(&current)==0;
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,gui_i18n_tr("Time zone"),SETTINGS_VIEW_DATETIME));
	lv_obj_t*selected=NULL,*item;
	settings_main.choose=settings_choose_zone;
	for(size_t index=0;index<settings_datetime_zone_count();index++){
		int32_t minutes=settings_datetime_zone_at(index);
		settings_datetime_zone_label(minutes,label,sizeof(label));
		item=settings_choice(list,label,(uintptr_t)(intptr_t)minutes,known&&minutes==current);
		if(known&&minutes==current)selected=item;
	}
	/* Open the long list where the zone in use is. */
	if(selected&&settings_main.shown!=SETTINGS_VIEW_TIMEZONE){
		lv_obj_update_layout(root);
		lv_obj_scroll_to_view_recursive(selected,LV_ANIM_OFF);
	}
}

static void settings_page_lock(lv_obj_t*root){
	const settings_idle_lock_option*current,*option;
	bool has_pin=settings_main.prefs.lock_pin_hash[0]!=0;
	lv_obj_t*page=settings_page_begin(root,gui_i18n_tr("Lock"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	lv_obj_t*item=aux_m3_list_item(list,SETTINGS_ICON_LOCK,gui_i18n_tr("Lock"),NULL);
	lv_obj_t*control=aux_m3_list_item_switch(item,settings_main.prefs.lock_enabled);
	char text[64];
	lv_obj_add_event_cb(control,settings_lock_toggled,LV_EVENT_VALUE_CHANGED,NULL);
	(void)aux_m3_section(page,gui_i18n_tr("Lock timeout"));
	list=aux_m3_list(page);
	settings_main.choose=settings_choose_idle_lock;
	current=settings_preferences_idle_lock_option_for_seconds(settings_main.prefs.idle_lock_sec);
	if(!current){
		snprintf(
			text,sizeof(text),"%u %s",(unsigned)settings_main.prefs.idle_lock_sec,
			gui_i18n_tr(settings_main.prefs.idle_lock_sec==1U?"second":"seconds")
		);
		item=settings_choice(list,text,settings_main.prefs.idle_lock_sec,true);
		lv_obj_remove_flag(item,LV_OBJ_FLAG_CLICKABLE);
	}
	for(size_t index=0;index<settings_preferences_idle_lock_option_count();index++){
		option=settings_preferences_idle_lock_option_at(index);
		if(option)(void)settings_choice(list,gui_i18n_tr(option->label),option->seconds,option==current);
	}
	(void)aux_m3_section(page,"PIN");
	list=aux_m3_list(page);
	item=aux_m3_list_item(list,NULL,gui_i18n_tr("Set PIN"),NULL);
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_set_pin,LV_EVENT_CLICKED,NULL);
	if(has_pin){
		item=aux_m3_list_item(list,NULL,gui_i18n_tr("Clear PIN"),NULL);
		lv_obj_add_event_cb(item,settings_clear_pin,LV_EVENT_CLICKED,NULL);
	}
}

static const char*settings_pin_feedback_text(settings_pin_feedback feedback){
	switch(feedback){
	case SETTINGS_PIN_FEEDBACK_TOO_SHORT:return gui_i18n_tr("PIN must contain at least 4 digits");
	case SETTINGS_PIN_FEEDBACK_MISMATCH:return gui_i18n_tr("PINs do not match");
	default:return NULL;
	}
}

static void settings_page_pin(lv_obj_t*root){
	/* A bullet per digit typed; three bytes each in UTF-8. */
	char masked[SETTINGS_PIN_MAX_LENGTH*4U+1U];
	bool confirm=settings_main.pin.stage==SETTINGS_PIN_STAGE_CONFIRM;
	size_t length=strlen(settings_main.pin.input),used=0;
	lv_obj_t*page=settings_page_begin(
		root,gui_i18n_tr(confirm?"Confirm PIN":"Enter new PIN"),SETTINGS_VIEW_LOCK
	);
	lv_obj_set_flex_align(page,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	for(size_t index=0;index<length&&used+4U<sizeof(masked);index++){
		memcpy(masked+used,"\xE2\x80\xA2",3U);
		used+=3U;
		if(index+1U<length)masked[used++]=' ';
	}
	masked[used]=0;
	settings_entry_display(page,masked,settings_pin_feedback_text(settings_main.pin.feedback));
	settings_keypad(page,false);
	settings_entry_actions(page,gui_i18n_tr(confirm?"Save PIN":"Continue"));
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

static void settings_page_cutout(lv_obj_t*root){
	lv_obj_t*page=settings_page_begin(
		root,settings_cutout_stage_text(settings_main.cutout.stage),SETTINGS_VIEW_DISPLAY
	);
	lv_obj_set_flex_align(page,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	settings_entry_display(
		page,settings_main.cutout.input,settings_cutout_feedback_text(settings_main.cutout.feedback)
	);
	settings_keypad(page,settings_cutout_entry_signed(&settings_main.cutout));
	settings_entry_actions(
		page,gui_i18n_tr(settings_main.cutout.stage==SETTINGS_CUTOUT_STAGE_HEIGHT?"Apply":"Continue")
	);
}

/*
 * The information model writes plain rows: "Name: value" lines, and indented
 * lines that continue the row above. Draw them as list items, with the action
 * rows (back, refresh) left to the app bar.
 */
static void settings_page_information(lv_obj_t*root,const char*title,settings_menu_action show){
	lv_obj_t*page,*bar,*list,*item=NULL,*action;
	char headline[96],supporting[256];
	show(&settings_main.information);
	page=settings_page_begin(root,title,SETTINGS_VIEW_HOME);
	bar=lv_obj_get_child(root,0);
	action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	lv_obj_add_event_cb(action,settings_redraw_clicked,LV_EVENT_CLICKED,NULL);
	list=aux_m3_list(page);
	supporting[0]=0;
	for(size_t index=0;index<settings_main.menu.count;index++){
		const settings_menu_row*row=&settings_main.menu.rows[index];
		const char*text=row->text?row->text:"";
		const char*split;
		/* Back and refresh live in the app bar, and the title is the bar's. */
		if(row->action||!strcmp(text,title))continue;
		if(text[0]==' '&&item){
			size_t used=strlen(supporting);
			while(*text==' ')text++;
			snprintf(supporting+used,sizeof(supporting)-used,"%s%s",used?"\n":"",text);
			aux_m3_list_item_set_supporting(item,supporting);
			continue;
		}
		split=strstr(text,": ");
		if(split&&(size_t)(split-text)<sizeof(headline)){
			memcpy(headline,text,(size_t)(split-text));
			headline[split-text]=0;
			snprintf(supporting,sizeof(supporting),"%s",split+2);
		}else{
			snprintf(headline,sizeof(headline),"%s",text);
			supporting[0]=0;
		}
		item=settings_static_item(list,NULL,headline,supporting[0]?supporting:NULL);
	}
}

static void settings_page_input(lv_obj_t*root){
	settings_page_information(root,gui_i18n_tr("Input devices"),settings_live_information_show_input);
}

static void settings_page_network(lv_obj_t*root){
	settings_page_information(root,gui_i18n_tr("Network"),settings_live_information_show_network);
}

static void settings_page_system(lv_obj_t*root){
	settings_page_information(root,gui_i18n_tr("System"),settings_live_information_show_system);
}

static void settings_page_about(lv_obj_t*root){
	lv_obj_t*page=settings_page_begin(root,gui_i18n_tr("About"),SETTINGS_VIEW_HOME);
	lv_obj_t*card=aux_m3_card(page,AUX_M3_CARD_FILLED);
	lv_obj_t*text;
	(void)aux_m3_text(card,AUX_M3_TEXT_TITLE,gui_i18n_tr("AuxiliaryOS Settings"));
	text=aux_m3_text(card,AUX_M3_TEXT_BODY_SMALL,gui_i18n_tr("Mobile + desktop shell prefs"));
	aux_m3_text_set_variant(text);
}

static void(*const settings_pages[SETTINGS_VIEW_COUNT])(lv_obj_t*root)={
	[SETTINGS_VIEW_HOME]=settings_page_home,
	[SETTINGS_VIEW_THEME]=settings_page_theme,
	[SETTINGS_VIEW_WALLPAPER]=settings_page_wallpaper,
	[SETTINGS_VIEW_DISPLAY]=settings_page_display,
	[SETTINGS_VIEW_NAV]=settings_page_nav,
	[SETTINGS_VIEW_LANGUAGE]=settings_page_language,
	[SETTINGS_VIEW_DATETIME]=settings_page_datetime,
	[SETTINGS_VIEW_TIMEZONE]=settings_page_timezone,
	[SETTINGS_VIEW_LOCK]=settings_page_lock,
	[SETTINGS_VIEW_PIN]=settings_page_pin,
	[SETTINGS_VIEW_CUTOUT]=settings_page_cutout,
	[SETTINGS_VIEW_INPUT]=settings_page_input,
	[SETTINGS_VIEW_NETWORK]=settings_page_network,
	[SETTINGS_VIEW_SYSTEM]=settings_page_system,
	[SETTINGS_VIEW_ABOUT]=settings_page_about,
};

/* Draws the current page into a cleaned screen; a redraw of the same page keeps its scroll. */
static void settings_draw(lv_obj_t*screen,int32_t scroll){
	settings_main.content=NULL;
	settings_main.clock_label=NULL;
	settings_main.choose=NULL;
	settings_pages[settings_main.page](screen);
	settings_main.shown=settings_main.page;
	if(settings_main.content&&scroll>0){
		lv_obj_update_layout(screen);
		lv_obj_scroll_to_y(settings_main.content,scroll,LV_ANIM_OFF);
	}
	settings_sync_ime();
}

static void settings_render_async(void*unused){
	int32_t scroll=0;
	(void)unused;
	settings_main.render_pending=false;
	if(!settings_main.screen)return;
	if(settings_main.content&&settings_main.shown==settings_main.page)
		scroll=lv_obj_get_scroll_y(settings_main.content);
	lv_obj_clean(settings_main.screen);
	settings_draw(settings_main.screen,scroll);
}

static void settings_build(lv_obj_t*screen,void*opaque){
	static lv_timer_t*ticker;
	(void)opaque;
	settings_main.screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	if(!ticker)ticker=lv_timer_create(settings_clock_update,1000,NULL);
	settings_draw(screen,0);
}

static bool settings_key_digit(uint16_t code,unsigned*digit){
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

/* Typing on the PIN and cutout pages; LVGL moves focus and presses the rest. */
static int settings_entry_key(uint16_t code,int32_t value){
	bool pin=settings_pin_entry_active(&settings_main.pin);
	unsigned digit;
	if(code==KEY_BACKSPACE){
		if(pin)settings_pin_backspace();
		else settings_cutout_backspace();
	}else if(value!=1)return AUX_LV_APP_EVENT_NONE;
	else if(code==KEY_ENTER||code==KEY_KPENTER){
		if(pin)settings_pin_submit();
		else settings_cutout_submit();
	}else if(!pin&&(code==KEY_MINUS||code==KEY_KPMINUS)&&settings_cutout_entry_signed(&settings_main.cutout))
		settings_cutout_sign();
	else if(settings_key_digit(code,&digit)){
		if(pin)settings_pin_digit(digit);
		else settings_cutout_digit(digit);
	}
	return AUX_LV_APP_EVENT_NONE;
}

static int settings_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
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
			if(result>0&&settings_main.page==SETTINGS_VIEW_INPUT)settings_open(SETTINGS_VIEW_INPUT);
		}
		break;
	default:break;
	}
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		settings_main.focused=true;
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		settings_main.focused=false;
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_DESTROYED:
		settings_main.focused=false;
		settings_pin_entry_cancel(&settings_main.pin);
		settings_cutout_entry_cancel(&settings_main.cutout);
		settings_sync_ime();
		return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_KEYBOARD_KEY:break;
	default:return AUX_LV_APP_EVENT_NONE;
	}
	if(event->input.input_type!=EV_KEY||!event->input.input_value||!settings_main.focused)
		return AUX_LV_APP_EVENT_NONE;
	if(event->input.input_code==KEY_ESC){
		if(event->input.input_value!=1)return AUX_LV_APP_EVENT_NONE;
		if(settings_main.page==SETTINGS_VIEW_HOME)return AUX_LV_APP_EVENT_QUIT;
		settings_go_back();
		return AUX_LV_APP_EVENT_NONE;
	}
	if(settings_pin_entry_active(&settings_main.pin)||settings_cutout_entry_active(&settings_main.cutout))
		return settings_entry_key(event->input.input_code,event->input.input_value);
	return AUX_LV_APP_EVENT_NONE;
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
		.live=true,
		.build=settings_build,
		.event=settings_event,
	};
	const char*socket_override=NULL;
	int opt,rc;
	shell_prefs_init(&settings_main.prefs);
	settings_row_menu_init(&settings_main.menu);
	settings_main.window_id=WINDOW_UAPI_ID_AUTO;
	settings_main.page=SETTINGS_VIEW_HOME;
	if(settings_live_information_init(
		&settings_main.information,&settings_main.menu,&settings_posix_backend,
		settings_reset_rows,NULL,settings_back,NULL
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
