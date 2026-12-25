/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include"menu.h"
#include"live-information.h"
#include"datetime.h"
#include"backlight.h"
#include"services.h"
#include"bluetooth.h"
#include"errors.h"
#include"../notification/protocol.h"
#include"vibration.h"
#include"usb-gadget.h"
#include<gui/form-factor.h>
#include<gui/file-chooser.h>
#include<gui/lvgl-app-host.h>
#include<gui/bus.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/i18n.h>
#include<gui/session.h>
#include<gui/shell-prefs.h>
#include<gui/wallpaper-client.h>
#include<gui/theme-pack.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/epoll.h>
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
	SETTINGS_VIEW_BACKLIGHT,
	SETTINGS_VIEW_NAV,
	SETTINGS_VIEW_LANGUAGE,
	SETTINGS_VIEW_DATETIME,
	SETTINGS_VIEW_TIMEZONE,
	SETTINGS_VIEW_LOCK,
	SETTINGS_VIEW_PIN,
	SETTINGS_VIEW_CUTOUT,
	SETTINGS_VIEW_INPUT,
	SETTINGS_VIEW_POINTER,
	SETTINGS_VIEW_VIBRATION,
	SETTINGS_VIEW_NETWORK,
	SETTINGS_VIEW_BLUETOOTH,
	SETTINGS_VIEW_SYSTEM,
	SETTINGS_VIEW_ABOUT,
	SETTINGS_VIEW_WIFI,
	SETTINGS_VIEW_WIFI_PASSWORD,
	SETTINGS_VIEW_PERFORMANCE,
	SETTINGS_VIEW_GOVERNOR,
	SETTINGS_VIEW_LOGGING,
	SETTINGS_VIEW_LOG_LEVEL,
	SETTINGS_VIEW_BOOT,
	SETTINGS_VIEW_FIRMWARE,
	SETTINGS_VIEW_SECURITY,
	SETTINGS_VIEW_STORAGE,
	SETTINGS_VIEW_NOTIFICATIONS,
	SETTINGS_VIEW_NOTIFICATION_CHANNEL,
	SETTINGS_VIEW_USB,
	SETTINGS_VIEW_COUNT,
}settings_view_id;

/* The services bus, a page's own bus, and the vibration service. */
#define SETTINGS_WATCH_FDS 4U

/* What a choice row stores: the page's setter receives the row's value. */
typedef void(*settings_choose_fn)(uintptr_t value);

typedef struct settings_ctx{
	shell_prefs prefs;
	settings_live_information information;
	aux_lv_window*window;
	lv_obj_t*screen;
	/* The scrolling body of the page on screen, to keep its place on a redraw. */
	lv_obj_t*content;
	int32_t scroll[SETTINGS_VIEW_COUNT];
	lv_obj_t*clock_label;
	settings_view_id page;
	settings_view_id shown;
	settings_view_id back;
	settings_choose_fn choose;
	char socket_path[UNIX_PATH_MAX];
	char status[128];
	settings_pin_entry pin;
	settings_cutout_entry cutout;
	settings_wifi_ap selected_ap;
	char password[256];
	bool password_overflow;
	char governor_choices[8][24];
	/* The focused control's text and place, to keep it across a page rebuild. */
	char focus_name[256];
	char saved_focus_name[SETTINGS_VIEW_COUNT][256];
	int saved_focus_index[SETTINGS_VIEW_COUNT];
	bool saved_focus_valid[SETTINGS_VIEW_COUNT];
	/* Rows the live information pages describe themselves with. */
	settings_menu menu;
	aux_theme_pack_info theme_packs[AUX_THEME_PACK_MAX];
	size_t theme_pack_count;
	const settings_preferences_ops*preferences;
	void*preferences_opaque;
	lv_obj_t*password_input;
	lv_timer_t*clock_timer;
	lv_timer_t*service_timer;
	lv_timer_t*secret_timer;
	lv_timer_t*vibration_timer;
	int watch_fd;
	int watched[SETTINGS_WATCH_FDS];
	uint32_t window_id;
	unsigned output;
	size_t selected_policy;
	size_t notification_channel;
	size_t governor_count;
	/* Density the output reports, 0 when unknown; shown and stepped from when dpi is automatic. */
	uint32_t output_dpi;
	uint32_t focus_cursor;
	int focus_index;
	bool focused,activity_paused,activity_hidden;
	bool restore_focus;
	bool ime_visible;
	bool render_pending;
	/* The page on screen asks the user to confirm a pairing or a USB trial. */
	bool confirming;
	bool log_console_level;
	bool vibration_page_foreground;
	/* The window may have come to the foreground or left it since the page last asked. */
	bool vibration_window_changed;
	bool vibration_scanning;
	settings_bluetooth bluetooth;
	settings_gadget usb;
	gui_file_chooser_call*chooser;
	int image_fd;
	char image_path[GUI_FILE_CHOOSER_PATH_MAX];
	unsigned functions;
	bool editing_functions,read_only,removable;
	struct{
		const char*method;
		char adapter[64],key[192];
		int64_t connection;
		ipcbus_value*args;
		lv_obj_t*item,*entry,*keyboard;
	}bt_actions[320];
	unsigned bt_count;
	struct{char key[192],text[7];bool used;}bt_drafts[64];
	char bt_focus[192];
	int64_t bt_focus_connection;
	bool bt_focus_entry;
	bool bt_focus_keyboard;
	uint32_t bt_focus_key;
	bool bt_focus_pair;
	lv_obj_t*bt_back;
	lv_obj_t*bt_refresh;
	const ipcbus_value*bt_device;
}settings_ctx;

static settings_ctx settings_main;
static bool vibration_foreground_cached;

static int settings_save(void*opaque,const shell_prefs*prefs){
	shell_prefs saved=*prefs;
	gui_wallpaper_state wallpaper;
	int bus;
	(void)opaque;
	if((bus=gui_bus())>=0&&gui_wallpaper_read(bus,&wallpaper)==0&&!wallpaper.image)
		saved.wallpaper=wallpaper.preset;
	return shell_prefs_save(&saved,NULL);
}

static const settings_preferences_ops settings_preferences={
	.save=settings_save,
};

/* The page shows the change itself; only a save or reload that failed leaves a status. */
static int settings_save_notify(const shell_prefs*previous){
	int result=settings_preferences_commit(
		&settings_main.prefs,previous,settings_main.preferences,settings_main.preferences_opaque,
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

static void settings_vibration_status_error(const char*operation,int error){
	settings_error_message(
		settings_main.status,sizeof(settings_main.status),operation,error
	);
}

static void settings_vibration_update(lv_timer_t*timer);
static bool settings_window_foreground(void);
static bool settings_vibration_foreground(void);
static void settings_watch_page(void);

static bool settings_vibration_worker_foreground(void){
	return __atomic_load_n(&vibration_foreground_cached,__ATOMIC_ACQUIRE);
}

static bool settings_vibration_intensity_allowed(void*opaque,unsigned intensity){
	(void)opaque;(void)intensity;
	return settings_vibration_active()&&settings_vibration_foreground();
}

static void settings_vibration_foreground_error(void){
	snprintf(settings_main.status,sizeof(settings_main.status),"%s",
		_("Vibration test requires the foreground window."));
}

static void settings_vibration_timer_stop(void){
	if(settings_main.vibration_timer)lv_timer_delete(settings_main.vibration_timer);
	settings_main.vibration_timer=NULL;
}

static void settings_vibration_stop_page(void){
	settings_vibration_timer_stop();
	settings_vibration_suspend();
}

static int settings_vibration_start_page(void){
	if(!settings_vibration_foreground()){errno=EAGAIN;return -1;}
	if(settings_vibration_activate()<0){
		settings_vibration_status_error(_("Vibration"),errno);
		return -1;
	}
	settings_main.status[0]=0;
	return 0;
}

static int settings_vibration_timer_start(void){
	if(settings_main.vibration_timer)return 0;
	errno=0;
	settings_main.vibration_timer=lv_timer_create(settings_vibration_update,20,NULL);
	return settings_main.vibration_timer?0:(errno?:ENOMEM);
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
	else (void)gui_wm_client_ime_hide(settings_main.socket_path,settings_main.window_id);
	settings_main.ime_visible=requested;
}

static void settings_render_async(void*unused);
static settings_view_id settings_parent_page(settings_view_id page);
static void settings_save_focus(settings_view_id page);
static void settings_focus_without_scroll(lv_obj_t*obj);

static void settings_usb_clear(void){
	if(settings_main.chooser)gui_file_chooser_cancel(settings_main.chooser);
	if(settings_main.image_fd>=0)close(settings_main.image_fd);
	settings_main.image_fd=-1;
	settings_main.image_path[0]=0;
	settings_main.editing_functions=false;
	settings_gadget_close(&settings_main.usb);
}

static void settings_password_clear(void){
	explicit_bzero(settings_main.password,sizeof(settings_main.password));
	settings_main.password_overflow=false;
	if(settings_main.password_input)lv_textarea_wipe_password(settings_main.password_input);
}

/* The window may go before the app does; its passphrase must not outlive it. */
static void settings_password_deleted(lv_event_t*event){
	if(lv_event_get_target(event)!=settings_main.password_input)return;
	explicit_bzero(settings_main.password,sizeof(settings_main.password));
	settings_main.password_overflow=false;
	settings_main.password_input=NULL;
}

static void settings_refresh_page(settings_view_id page){
	switch(page){
	case SETTINGS_VIEW_WIFI:
	case SETTINGS_VIEW_WIFI_PASSWORD:
		settings_services_refresh_wifi();
		break;
	case SETTINGS_VIEW_PERFORMANCE:
	case SETTINGS_VIEW_GOVERNOR:
		settings_services_refresh_dvfs();
		break;
	case SETTINGS_VIEW_LOGGING:
	case SETTINGS_VIEW_LOG_LEVEL:
		settings_services_refresh_log();
		break;
	case SETTINGS_VIEW_BOOT:settings_services_refresh_boot();break;
	case SETTINGS_VIEW_FIRMWARE:settings_services_refresh_smbios();break;
	case SETTINGS_VIEW_SECURITY:settings_services_refresh_secrets();break;
	case SETTINGS_VIEW_STORAGE:settings_services_refresh_blocks();break;
	case SETTINGS_VIEW_NOTIFICATIONS:
	case SETTINGS_VIEW_NOTIFICATION_CHANNEL:
		settings_services_refresh_notifications();
		break;
	default:break;
	}
}

/* Secrets and confirmations take no injected input; other pages keep the injected Back key. */
static void settings_sync_secure(void){
	if(settings_main.window)(void)aux_lv_window_set_secure_input(
		settings_main.window,settings_main.confirming||
		settings_main.page==SETTINGS_VIEW_WIFI_PASSWORD||settings_main.page==SETTINGS_VIEW_PIN);
}

/*
 * Pages are rebuilt from the model after every change. The rebuild waits for
 * the next timer pass, because the change usually comes from an event of an
 * object the rebuild deletes.
 */
static void settings_open(settings_view_id page){
	if(settings_main.content&&settings_main.shown==settings_main.page){
		settings_main.scroll[settings_main.page]=lv_obj_get_scroll_y(settings_main.content);
		settings_save_focus(settings_main.page);
	}
	settings_view_id previous=settings_main.page;
	if(previous==SETTINGS_VIEW_USB&&page!=SETTINGS_VIEW_USB)settings_usb_clear();
	if(settings_main.page==SETTINGS_VIEW_WIFI_PASSWORD&&page!=SETTINGS_VIEW_WIFI_PASSWORD)
		settings_password_clear();
	if(previous==SETTINGS_VIEW_VIBRATION&&page!=SETTINGS_VIEW_VIBRATION)
		settings_vibration_stop_page();
	settings_main.page=page;
	settings_main.back=settings_parent_page(page);
	if(page!=SETTINGS_VIEW_VIBRATION)
		__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
	settings_sync_secure();
	settings_watch_page();
	settings_main.vibration_page_foreground=
		page==SETTINGS_VIEW_VIBRATION&&settings_vibration_foreground();
	if(page==SETTINGS_VIEW_VIBRATION&&previous!=SETTINGS_VIEW_VIBRATION&&
	   settings_vibration_foreground())
		(void)settings_vibration_start_page();
	if(page==SETTINGS_VIEW_VIBRATION&&!settings_vibration_active()&&
	   !settings_vibration_scanning()&&
	   settings_main.vibration_timer)
		settings_vibration_stop_page();
	settings_main.vibration_scanning=page==SETTINGS_VIEW_VIBRATION&&
		settings_vibration_scanning();
	if(settings_main.render_pending)return;
	settings_refresh_page(page);
	settings_main.render_pending=true;
	lv_async_call(settings_render_async,NULL);
}

/* A move the user asked for: an old error does not follow them to the next page. */
static void settings_go(settings_view_id page){
	settings_main.status[0]=0;
	settings_open(page);
}

static settings_view_id settings_parent_page(settings_view_id page){
	switch(page){
	case SETTINGS_VIEW_TIMEZONE:return SETTINGS_VIEW_DATETIME;
	case SETTINGS_VIEW_LOCK:return SETTINGS_VIEW_SECURITY;
	case SETTINGS_VIEW_PIN:return SETTINGS_VIEW_LOCK;
	case SETTINGS_VIEW_CUTOUT:return SETTINGS_VIEW_DISPLAY;
	case SETTINGS_VIEW_WIFI_PASSWORD:return SETTINGS_VIEW_WIFI;
	case SETTINGS_VIEW_GOVERNOR:return SETTINGS_VIEW_PERFORMANCE;
	case SETTINGS_VIEW_LOG_LEVEL:return SETTINGS_VIEW_LOGGING;
	case SETTINGS_VIEW_NOTIFICATION_CHANNEL:return SETTINGS_VIEW_NOTIFICATIONS;
	default:return SETTINGS_VIEW_HOME;
	}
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
	if(settings_main.page==SETTINGS_VIEW_BLUETOOTH)
		settings_main.bt_back=navigation;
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
static lv_obj_t*settings_choice_with_cb(
	lv_obj_t*list,const char*label,uintptr_t value,bool selected,lv_event_cb_t callback
){
	lv_obj_t*item=aux_m3_list_item(list,NULL,label,NULL);
	lv_obj_t*mark=aux_m3_text(aux_m3_list_item_trailing(item),AUX_M3_TEXT_BODY,LV_SYMBOL_OK);
	aux_m3_list_item_set_selected(item,selected);
	if(!selected)lv_obj_add_flag(mark,LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(item,callback,LV_EVENT_CLICKED,(void*)value);
	return item;
}

static lv_obj_t*settings_choice(lv_obj_t*list,const char*label,uintptr_t value,bool selected){
	return settings_choice_with_cb(list,label,value,selected,settings_choice_clicked);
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

/* A row that names an action and keeps its button reachable by name. */
static lv_obj_t*settings_action_item(
	lv_obj_t*list,const char*icon,const char*headline,const char*supporting,
	const char*action,lv_event_cb_t callback,void*user
){
	lv_obj_t*item=settings_static_item(list,icon,headline,supporting);
	lv_obj_t *button = aux_m3_button(
		aux_m3_list_item_trailing(item), AUX_M3_BUTTON_TONAL, NULL, action
	);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,user);
	return item;
}

static const char*settings_log_level_label(int level){
	static const char*const labels[]={
		N_("Emergency"),N_("Alert"),N_("Critical"),N_("Error"),N_("Warning"),
		N_("Notice"),N_("Info"),N_("Debug"),N_("Verbose"),
	};
	return level>=0&&level<(int)(sizeof(labels)/sizeof(labels[0]))?_(labels[level]):_("Unknown");
}

static const char*settings_wifi_security_label(const char*security){
	if(!strcmp(security,"sae"))return _("WPA3");
	if(!strcmp(security,"psk-sha256"))return _("WPA2-SHA256");
	if(!strcmp(security,"psk"))return _("WPA2");
	if(!strcmp(security,"psk-tkip"))
		return _("WPA/WPA2 (legacy TKIP)");
	if(!strcmp(security,"open"))return _("Open");
	if(!strcmp(security,"unsupported"))return _("Unsupported security");
	return _("Unknown");
}

static bool settings_wifi_connection_active(const settings_wifi*wifi){
	return wifi->claimed||wifi->authorized||(wifi->valid&&
		((wifi->authentication[0]&&strcmp(wifi->authentication,"idle"))||
		(wifi->state[0]&&strcmp(wifi->state,"idle"))));
}

static const char*settings_wifi_state_label(const char*state){
	if(!strcmp(state,"idle"))return _("Idle");
	if(!strcmp(state,"authenticating"))return _("Authenticating");
	if(!strcmp(state,"authenticated"))return _("Authenticated");
	if(!strcmp(state,"associating"))return _("Associating");
	if(!strcmp(state,"associated"))return _("Associated");
	return state&&state[0]?state:_("Unknown");
}

static const char*settings_wifi_auth_label(const char*authentication){
	if (!strcmp(authentication, "idle"))
		return _("Not connected");
	if(!strcmp(authentication,"scanning"))return _("Scanning");
	if(!strcmp(authentication,"authenticating"))return _("Authenticating");
	if(!strcmp(authentication,"associating"))return _("Associating");
	if(!strcmp(authentication,"four-way"))return _("Four-way handshake");
	if(!strcmp(authentication,"connected"))return _("Connected");
	if(!strcmp(authentication,"reconnecting"))return _("Reconnecting");
	return authentication&&authentication[0]?authentication:_("Idle");
}

static void settings_fact(lv_obj_t*list,const char*label,const char*value){
	if(value&&value[0])(void)settings_static_item(list,NULL,label,value);
}

static void settings_frequency(char*out,size_t size,int64_t hz){
	if(hz>=1000000000LL)snprintf(out,size,"%lld.%02lld GHz",hz/1000000000LL,
		hz%1000000000LL/10000000LL);
	else if(hz>0)snprintf(out,size,"%lld MHz",hz/1000000LL);
	else snprintf(out,size,"-");
}

/* The density in use: an automatic dpi resolves to the output's report. */
static uint32_t settings_effective_dpi(void){
	return shell_prefs_resolve_dpi(settings_main.prefs.dpi,settings_main.output_dpi);
}

static const char*settings_mode_label(shell_prefs_mode mode){
	switch(mode){
	case SHELL_PREFS_MODE_DESKTOP:return _("Mode: Desktop");
	case SHELL_PREFS_MODE_MOBILE:return _("Mode: Mobile");
	case SHELL_PREFS_MODE_EINK:return _("Mode: E-ink");
	case SHELL_PREFS_MODE_TABLET:return _("Mode: Tablet");
	case SHELL_PREFS_MODE_WATCH:return _("Mode: Watch");
	case SHELL_PREFS_MODE_CAR:return _("Mode: Car");
	case SHELL_PREFS_MODE_TV:return _("Mode: TV");
	default:return _("Mode: Auto");
	}
}

static const char*settings_theme_label(shell_prefs_theme theme){
	switch(theme){
	case SHELL_PREFS_THEME_LIGHT:return _("Light");
	case SHELL_PREFS_THEME_HIGH_CONTRAST:return _("High contrast");
	default:return _("Dark");
	}
}

static const aux_theme_pack_info*settings_theme_pack(void){
	for(size_t index=0;index<settings_main.theme_pack_count;index++)
		if(!strcmp(settings_main.theme_packs[index].id,settings_main.prefs.theme_pack))
			return &settings_main.theme_packs[index];
	return NULL;
}

static const char*settings_theme_pack_label(void){
	const aux_theme_pack_info*pack=settings_theme_pack();
	return pack?pack->name:settings_theme_label(settings_main.prefs.theme);
}

static const char*settings_wallpaper_label(shell_prefs_wallpaper wallpaper){
	switch(wallpaper){
	case SHELL_PREFS_WALLPAPER_AURORA:return _("Aurora");
	case SHELL_PREFS_WALLPAPER_DUSK:return _("Dusk");
	case SHELL_PREFS_WALLPAPER_MIST:return _("Mist");
	case SHELL_PREFS_WALLPAPER_SOLID:return _("Solid");
	case SHELL_PREFS_WALLPAPER_LIVE:return _("Live");
	default:return _("Auto");
	}
}

static const char*settings_nav_label(shell_prefs_nav nav){
	return nav==SHELL_PREFS_NAV_GESTURES?_("Fullscreen gestures"):_("Bottom buttons");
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
	const aux_theme_pack_info*pack;
	shell_prefs previous=settings_main.prefs;
	if(!value||value>settings_main.theme_pack_count)return;
	pack=&settings_main.theme_packs[value-1U];
	snprintf(settings_main.prefs.theme_pack,
		sizeof(settings_main.prefs.theme_pack),"%s",pack->id);
	settings_main.prefs.theme=pack->appearance;
	settings_commit(&previous);
}

static void settings_choose_wallpaper(uintptr_t value){
	gui_wallpaper_state current,updated;
	bool changed=false;
	int bus;
	if(value>SHELL_PREFS_WALLPAPER_LIVE)return;
	if((bus=gui_bus())<0||gui_wallpaper_read(bus,&current)<0||
		gui_wallpaper_set_preset(bus,current.id,(shell_prefs_wallpaper)value,&updated,&changed)<0){
		snprintf(settings_main.status,sizeof(settings_main.status),"%s",strerror(errno));
		settings_open(settings_main.page);
		return;
	}
	settings_main.prefs.wallpaper=updated.preset;
	(void)changed;
	settings_main.status[0]=0;
	settings_open(settings_main.page);
}

static void settings_choose_nav(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.nav=(shell_prefs_nav)value;
	settings_commit(&previous);
}

static void settings_nav_choice_clicked(lv_event_t *event)
{
	settings_choose_nav((uintptr_t)lv_event_get_user_data(event));
}

static const char*settings_gesture_sensitivity_label(uint32_t value){
	switch(value){
	case 0:return _("Low");
	case 2:return _("High");
	default:return _("Medium");
	}
}

static void settings_choose_gesture_sensitivity(uintptr_t value){
	shell_prefs previous=settings_main.prefs;
	if(value>2)return;
	settings_main.prefs.gesture_sensitivity=(uint32_t)value;
	settings_commit(&previous);
}

static void settings_shift_gesture_edge(lv_event_t*event){
	uintptr_t direction=(uintptr_t)lv_event_get_user_data(event);
	shell_prefs previous=settings_main.prefs;
	uint32_t value=previous.gesture_edge_width_dp;
	if(direction){
		if(value<=SHELL_PREFS_GESTURE_EDGE_MAX-4U)value+=4U;
		else value=SHELL_PREFS_GESTURE_EDGE_MAX;
	}else{
		if(value>=SHELL_PREFS_GESTURE_EDGE_MIN+4U)value-=4U;
		else value=SHELL_PREFS_GESTURE_EDGE_MIN;
	}
	if(value==previous.gesture_edge_width_dp)return;
	settings_main.prefs.gesture_edge_width_dp=value;
	settings_commit(&previous);
}

static void settings_gesture_sensitivity_choice_clicked(lv_event_t *event)
{
	settings_choose_gesture_sensitivity((uintptr_t)lv_event_get_user_data(event));
}

static void settings_gesture_handle_toggled(lv_event_t*event){
	lv_obj_t*control=lv_event_get_target(event);
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.gesture_handle_visible=lv_obj_has_state(control,LV_STATE_CHECKED);
	if(settings_main.prefs.gesture_handle_visible==previous.gesture_handle_visible)return;
	settings_commit(&previous);
}

static void settings_gesture_immersive_toggled(lv_event_t*event){
	lv_obj_t*control=lv_event_get_target(event);
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.gesture_immersive=lv_obj_has_state(control,LV_STATE_CHECKED);
	if(settings_main.prefs.gesture_immersive==previous.gesture_immersive)return;
	settings_commit(&previous);
}

static void settings_show_fps_toggled(lv_event_t*event){
	lv_obj_t*control=lv_event_get_target(event);
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.show_fps=lv_obj_has_state(control,LV_STATE_CHECKED);
	if(settings_main.prefs.show_fps==previous.show_fps)return;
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

static const char*settings_importance_label(notification_importance importance){
	switch(importance){
	case NOTIFICATION_IMPORTANCE_LOW:return _("Low");
	case NOTIFICATION_IMPORTANCE_HIGH:return _("High");
	default:return _("Normal");
	}
}

static const char*settings_notification_app(const notification_channel*channel){
	return channel->app[0]?channel->app:_("Notification");
}

static const char*settings_notification_category(const notification_channel*channel){
	return channel->category[0]?channel->category:_("Default");
}

static void settings_notification_finish(int result,const char*operation){
	if(result<0)settings_status_error(operation,errno);
	else settings_main.status[0]=0;
	settings_services_refresh_notifications();
	settings_open(settings_main.page);
}

static void settings_choose_dnd(uintptr_t value){
	settings_services*services=settings_services_state();
	int result=-1;
	if(value>2U){errno=EINVAL;settings_status_error("Set notifications",errno);settings_open(settings_main.page);return;}
	if(services->bus>=0)result=notification_client_set_dnd(
		services->bus,NOTIFICATION_BUS_PATH,value!=0,value!=2
	);
	else errno=ENOENT;
	settings_notification_finish(result,"Set do not disturb");
}

static void settings_choose_notification_importance(uintptr_t value){
	settings_services*services=settings_services_state();
	notification_channel channel;
	int result=-1;
	if(!services->notifications_present||
		settings_main.notification_channel>=services->notifications.count||
		value>NOTIFICATION_IMPORTANCE_HIGH){
		errno=EINVAL;
		settings_notification_finish(-1,"Set notification channel");
		return;
	}
	channel=services->notifications.channels[settings_main.notification_channel];
	channel.importance=(notification_importance)value;
	if(services->bus>=0)result=notification_client_set_channel(
		services->bus,NOTIFICATION_BUS_PATH,&channel
	);
	else errno=ENOENT;
	settings_notification_finish(result,"Set notification channel");
}

static void settings_choose_notification_bypass(uintptr_t value){
	settings_services*services=settings_services_state();
	notification_channel channel;
	int result=-1;
	if(!services->notifications_present||
		settings_main.notification_channel>=services->notifications.count||value>1U){
		errno=EINVAL;
		settings_notification_finish(-1,"Set notification channel");
		return;
	}
	channel=services->notifications.channels[settings_main.notification_channel];
	channel.bypass_dnd=value!=0;
	if(services->bus>=0)result=notification_client_set_channel(
		services->bus,NOTIFICATION_BUS_PATH,&channel
	);
	else errno=ENOENT;
	settings_notification_finish(result,"Set notification channel");
}

static void settings_notification_channel_clicked(lv_event_t*event){
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	if(index>=settings_services_state()->notifications.count)return;
	settings_main.notification_channel=index;
	settings_go(SETTINGS_VIEW_NOTIFICATION_CHANNEL);
}

static void settings_notification_importance_clicked(lv_event_t*event){
	settings_choose_notification_importance((uintptr_t)lv_event_get_user_data(event));
}

static void settings_notification_bypass_clicked(lv_event_t*event){
	settings_choose_notification_bypass((uintptr_t)lv_event_get_user_data(event));
}

static void settings_dpi_step(lv_event_t*event){
	bool increase=lv_event_get_user_data(event)!=NULL;
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.dpi=settings_preferences_step_dpi(settings_effective_dpi(),increase);
	if(settings_main.prefs.dpi==previous.dpi)return;
	settings_commit(&previous);
}

static void settings_brightness_step(lv_event_t*event){
	bool increase=lv_event_get_user_data(event)!=NULL;
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.brightness=settings_preferences_step_brightness(
		settings_main.prefs.brightness,increase
	);
	if(settings_main.prefs.brightness==previous.brightness)return;
	if(settings_backlight_apply_output(settings_main.output,settings_main.prefs.brightness)<0&&
		settings_backlight_apply(NULL,settings_main.prefs.brightness)<0)
		settings_status_error("Backlight",errno);
	settings_commit(&previous);
}

static void settings_pointer_speed_step(lv_event_t*event){
	bool increase=lv_event_get_user_data(event)!=NULL;
	shell_prefs previous=settings_main.prefs;
	settings_main.prefs.pointer_speed=settings_preferences_step_pointer_speed(
		settings_main.prefs.pointer_speed,increase
	);
	if(settings_main.prefs.pointer_speed==previous.pointer_speed)return;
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
	if(shell_prefs_remove_pin()<0){settings_status_error("Clear PIN",errno);return;}
	settings_main.prefs.lock_pin_hash[0]=0;
	settings_commit(&previous);
}

static void settings_wifi_scan_clicked(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	if(settings_services_wifi_scan()<0)settings_status_error(_("Scan"),errno);
	settings_open(SETTINGS_VIEW_WIFI);
}

static void settings_wifi_disconnect_clicked(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	if(settings_services_wifi_disconnect()<0)settings_status_error(_("Disconnect"),errno);
	settings_open(SETTINGS_VIEW_WIFI);
}

static void settings_wifi_ap_clicked(lv_event_t*event){
	settings_services*services=settings_services_state();
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	int result,saved;
	settings_main.status[0]=0;
	if(index>=services->wifi.count){errno=EINVAL;result=-1;}
	else if(!strcmp(services->wifi.aps[index].security,"unsupported")){
		snprintf(settings_main.status,sizeof(settings_main.status),"%s",
			_("This network uses a security type that is not supported."));
		settings_open(SETTINGS_VIEW_WIFI);
		return;
	}
	else if(!services->wifi.aps[index].ssid_length){
		snprintf(settings_main.status,sizeof(settings_main.status),"%s",
			_("Hidden networks need an SSID and are not supported here."));
		settings_open(SETTINGS_VIEW_WIFI);
		return;
	}
	else if(services->wifi.aps[index].open)
		result=settings_services_wifi_connect(index,NULL);
	else{
		settings_main.selected_ap=services->wifi.aps[index];
		settings_password_clear();
		settings_go(SETTINGS_VIEW_WIFI_PASSWORD);
		return;
	}
	saved=errno;
	settings_password_clear();
	if(result<0)settings_status_error(_("Connect"),saved);
	settings_open(SETTINGS_VIEW_WIFI);
}

static void settings_password_changed(lv_event_t*event){
	const char*text=lv_textarea_get_text(lv_event_get_target(event));
	size_t length=text?strlen(text):0;
	explicit_bzero(settings_main.password,sizeof(settings_main.password));
	if(length>=sizeof(settings_main.password)){
		settings_main.password_overflow=true;
	}else{
		if(length)memcpy(settings_main.password,text,length);
		settings_main.password[length]=0;
		settings_main.password_overflow=false;
	}
}

static void settings_password_submit(lv_event_t*event){
	size_t length=strlen(settings_main.password);
	bool sae=!strcmp(settings_main.selected_ap.security,"sae");
	int result,saved;
	(void)event;
	settings_main.status[0]=0;
	if(settings_main.password_overflow||
		!settings_services_wifi_password_valid(
			settings_main.selected_ap.security,settings_main.password,length
		)){
		snprintf(settings_main.status,sizeof(settings_main.status),"%s",sae?
			_("Passphrase must be 1 to 255 UTF-8 bytes."):
			_("Passphrase must be 8 to 63 UTF-8 bytes or 64 hex digits."));
		settings_open(SETTINGS_VIEW_WIFI_PASSWORD);
		return;
	}
	result=settings_services_wifi_connect_ap(
		&settings_main.selected_ap,settings_main.password
	);
	saved=errno;
	settings_password_clear();
	if(result<0)settings_status_error(_("Connect"),saved);
	settings_open(result<0?SETTINGS_VIEW_WIFI_PASSWORD:SETTINGS_VIEW_WIFI);
}

static void settings_governor_clicked(lv_event_t*event){
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	if(index>=settings_services_state()->dvfs_count)return;
	settings_main.selected_policy=index;
	settings_main.governor_count=0;
	settings_go(SETTINGS_VIEW_GOVERNOR);
}

static void settings_choose_governor(uintptr_t value){
	settings_services*services=settings_services_state();
	int saved;
	settings_main.status[0]=0;
	if(value>=settings_main.governor_count||
		settings_main.selected_policy>=services->dvfs_count){
		settings_status_error(_("Set governor"),EINVAL);
	}else if(settings_services_set_governor(
		settings_main.selected_policy,settings_main.governor_choices[value]
	)<0){
		saved=errno;
		settings_status_error(_("Set governor"),saved);
	}
	settings_open(SETTINGS_VIEW_GOVERNOR);
}

static void settings_log_level_clicked(lv_event_t*event){
	settings_main.log_console_level=lv_event_get_user_data(event)!=NULL;
	settings_go(SETTINGS_VIEW_LOG_LEVEL);
}

static void settings_choose_log_level(uintptr_t value){
	int saved;
	settings_main.status[0]=0;
	if(settings_services_set_level(settings_main.log_console_level,(int)value)<0){
		saved=errno;
		settings_status_error(_("Set log level"),saved);
	}
	settings_open(SETTINGS_VIEW_LOG_LEVEL);
}

static void settings_boot_rescan_clicked(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	if(settings_services_rescan_boot()<0)settings_status_error(_("Rescan"),errno);
	settings_open(SETTINGS_VIEW_BOOT);
}

static void settings_choose_vibration_intensity(uintptr_t value){
	settings_main.status[0]=0;
	if(settings_vibration_set_intensity((unsigned)value)<0)
		settings_vibration_status_error(_("Set vibration intensity"),errno);
	settings_open(SETTINGS_VIEW_VIBRATION);
}

static void settings_vibration_single_clicked(lv_event_t*event){
	int result;
	bool had_status=settings_main.status[0]!=0;
	(void)event;
	if(!settings_vibration_foreground()){
		settings_vibration_stop_page();
		settings_vibration_foreground_error();
		settings_open(SETTINGS_VIEW_VIBRATION);
		return;
	}
	settings_main.status[0]=0;
	if((result=settings_vibration_play_single())<0){
		if(errno==EAGAIN)return;
		settings_vibration_status_error(_("Vibration"),errno);
		settings_vibration_stop_page();
		settings_open(SETTINGS_VIEW_VIBRATION);
	}else if(had_status)settings_open(SETTINGS_VIEW_VIBRATION);
}

static void settings_vibration_pattern_clicked(lv_event_t*event){
	int result,timer_error;
	bool had_status=settings_main.status[0]!=0;
	(void)event;
	if(!settings_vibration_foreground()){
		settings_vibration_stop_page();
		settings_vibration_foreground_error();
		settings_open(SETTINGS_VIEW_VIBRATION);
		return;
	}
	settings_main.status[0]=0;
	if((result=settings_vibration_play_pattern(settings_vibration_now_ms()))<0){
		settings_vibration_status_error(_("Vibration"),errno);
		settings_vibration_stop_page();
		settings_open(SETTINGS_VIEW_VIBRATION);
	}else if(result>0&&(timer_error=settings_vibration_timer_start())!=0){
		settings_vibration_stop_page();
		settings_vibration_status_error(_("Vibration"),timer_error);
		settings_open(SETTINGS_VIEW_VIBRATION);
	}else if(had_status)settings_open(SETTINGS_VIEW_VIBRATION);
}

static void settings_vibration_retry_clicked(lv_event_t*event){
	(void)event;
	settings_main.status[0]=0;
	if(!settings_vibration_foreground()){
		settings_vibration_stop_page();
		settings_vibration_foreground_error();
		settings_open(SETTINGS_VIEW_VIBRATION);
		return;
	}
	(void)settings_vibration_start_page();
	settings_open(SETTINGS_VIEW_VIBRATION);
}

static void settings_vibration_update(lv_timer_t*timer){
	int result,saved;
	if(settings_main.page!=SETTINGS_VIEW_VIBRATION){
		settings_vibration_timer_stop();
		return;
	}
	if(settings_vibration_scanning()||!settings_vibration_active()){
		settings_vibration_timer_stop();
		return;
	}
	if(!settings_vibration_foreground()){
		settings_vibration_stop_page();
		settings_open(SETTINGS_VIEW_VIBRATION);
		return;
	}
	result=settings_vibration_tick(settings_vibration_now_ms());
	if(result<0){
		saved=errno;
		settings_vibration_stop_page();
		settings_vibration_status_error(_("Vibration"),saved);
		settings_open(SETTINGS_VIEW_VIBRATION);
		errno=saved;
	}else if(!result)settings_vibration_timer_stop();
	(void)timer;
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
	button=aux_m3_button(row,AUX_M3_BUTTON_TEXT,NULL,_("Cancel"));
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

static void settings_page_home(lv_obj_t *root)
{
	char line[96], clock[16] = "--:--", zone[SETTINGS_DATETIME_ZONE_TEXT_MAX] = "";
	time_t now = time(NULL);
	struct tm local;
	int32_t minutes;
	lv_obj_t *page = settings_page_begin(root, _("Settings"), SETTINGS_VIEW_HOME);
	lv_obj_t *list;

	(void)aux_m3_section(page, _("Network & internet"));
	list = aux_m3_list(page);
	(void)settings_link(list, LV_SYMBOL_WIFI, _("Wi-Fi"), NULL, SETTINGS_VIEW_WIFI);
	(void)settings_link(list, SETTINGS_ICON_GLOBE, _("Network"), NULL, SETTINGS_VIEW_NETWORK);

	(void)aux_m3_section(page, _("Connected devices"));
	list = aux_m3_list(page);
	(void)settings_link(list, LV_SYMBOL_BLUETOOTH, _("Bluetooth"), NULL, SETTINGS_VIEW_BLUETOOTH);
	(void)settings_link(list, LV_SYMBOL_KEYBOARD, _("Input devices"), NULL, SETTINGS_VIEW_INPUT);
	snprintf(line, sizeof(line), "%u%%", (unsigned)settings_main.prefs.pointer_speed);
	(void)settings_link(list, LV_SYMBOL_SETTINGS, _("Pointer"), line, SETTINGS_VIEW_POINTER);
	(void)settings_link(list,LV_SYMBOL_USB,_("USB Gadget"),NULL,SETTINGS_VIEW_USB);
	(void)settings_link(list,LV_SYMBOL_PLAY,_("Vibration test"),
		settings_vibration_available()?_("Available"):_("Unavailable"),
		SETTINGS_VIEW_VIBRATION);

	(void)aux_m3_section(page, _("Notifications"));
	list = aux_m3_list(page);
	(void)settings_link(list, LV_SYMBOL_BELL, _("Notifications"), NULL, SETTINGS_VIEW_NOTIFICATIONS);

	(void)aux_m3_section(page, _("Display & appearance"));
	list = aux_m3_list(page);
	snprintf(
		line, sizeof(line), "%s, %u dpi", settings_mode_label(settings_main.prefs.mode),
		(unsigned)settings_effective_dpi()
	);
	(void)settings_link(list, SETTINGS_ICON_DESKTOP, _("Display"), line, SETTINGS_VIEW_DISPLAY);
	settings_backlight_label(settings_main.prefs.brightness, line, sizeof(line));
	(void)settings_link(list, LV_SYMBOL_IMAGE, _("Backlight"), line, SETTINGS_VIEW_BACKLIGHT);
	(void)settings_link(
		list, LV_SYMBOL_IMAGE, _("Wallpaper"),
		settings_wallpaper_label(settings_main.prefs.wallpaper), SETTINGS_VIEW_WALLPAPER
	);
	(void)settings_link(
		list, LV_SYMBOL_TINT, _("Theme"),
		settings_theme_pack_label(), SETTINGS_VIEW_THEME
	);

	(void)aux_m3_section(page, _("Storage & performance"));
	list = aux_m3_list(page);
	(void)settings_link(list, LV_SYMBOL_DIRECTORY, _("Storage"), NULL, SETTINGS_VIEW_STORAGE);
	(void)settings_link(list, LV_SYMBOL_PLAY, _("Performance"), NULL, SETTINGS_VIEW_PERFORMANCE);

	(void)aux_m3_section(page, _("Security & privacy"));
	list = aux_m3_list(page);
	(void)settings_link(list, SETTINGS_ICON_LOCK, _("Security"), NULL, SETTINGS_VIEW_SECURITY);

	(void)aux_m3_section(page, _("System"));
	list = aux_m3_list(page);
	(void)settings_link(
		list, SETTINGS_ICON_GLOBE, _("Language"),
		gui_i18n_locale_label(settings_main.prefs.language), SETTINGS_VIEW_LANGUAGE
	);
	if (localtime_r(&now, &local))
		(void)strftime(clock, sizeof(clock), "%H:%M", &local);
	if (settings_datetime_current_zone(&minutes) == 0)
		settings_datetime_zone_label(minutes, zone, sizeof(zone));
	snprintf(line, sizeof(line), "%s, %s", clock, zone);
	(void)settings_link(list, SETTINGS_ICON_CLOCK, _("Date & time"), line, SETTINGS_VIEW_DATETIME);
	(void)settings_link(
		list, LV_SYMBOL_HOME, _("Navigation"),
		settings_nav_label(settings_main.prefs.nav), SETTINGS_VIEW_NAV
	);
	(void)settings_link(list, LV_SYMBOL_LIST, _("Logging"), NULL, SETTINGS_VIEW_LOGGING);
	(void)settings_link(list, LV_SYMBOL_DRIVE, _("Boot entries"), NULL, SETTINGS_VIEW_BOOT);
	(void)settings_link(list, SETTINGS_ICON_DESKTOP, _("Firmware"), NULL, SETTINGS_VIEW_FIRMWARE);
	(void)settings_link(list, LV_SYMBOL_SETTINGS, _("System info"), NULL, SETTINGS_VIEW_SYSTEM);

	(void)aux_m3_section(page, _("About device"));
	list = aux_m3_list(page);
	(void)settings_link(list, SETTINGS_ICON_INFO, _("About"), NULL, SETTINGS_VIEW_ABOUT);
}

static void settings_page_theme(lv_obj_t*root){
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,_("Theme"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_theme;
	for(size_t index=0;index<settings_main.theme_pack_count;index++){
		const aux_theme_pack_info*pack=&settings_main.theme_packs[index];
		(void)settings_choice(list,pack->name,index+1U,
			!strcmp(pack->id,settings_main.prefs.theme_pack));
	}
}

static void settings_page_wallpaper(lv_obj_t*root){
	static const shell_prefs_wallpaper wallpapers[]={
		SHELL_PREFS_WALLPAPER_AUTO,SHELL_PREFS_WALLPAPER_AURORA,SHELL_PREFS_WALLPAPER_DUSK,
		SHELL_PREFS_WALLPAPER_MIST,SHELL_PREFS_WALLPAPER_SOLID,
		SHELL_PREFS_WALLPAPER_LIVE,
	};
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,_("Wallpaper"),SETTINGS_VIEW_HOME));
	settings_main.choose=settings_choose_wallpaper;
	for(size_t index=0;index<sizeof(wallpapers)/sizeof(wallpapers[0]);index++)(void)settings_choice(
		list,settings_wallpaper_label(wallpapers[index]),wallpapers[index],
		settings_main.prefs.wallpaper==wallpapers[index]
	);
}

static void settings_page_display(lv_obj_t*root){
	static const shell_prefs_mode modes[]={
		SHELL_PREFS_MODE_AUTO,SHELL_PREFS_MODE_MOBILE,SHELL_PREFS_MODE_TABLET,
		SHELL_PREFS_MODE_DESKTOP,SHELL_PREFS_MODE_EINK,
		SHELL_PREFS_MODE_WATCH,SHELL_PREFS_MODE_CAR,SHELL_PREFS_MODE_TV,
	};
	char line[96];
	lv_obj_t*page=settings_page_begin(root,_("Display"),SETTINGS_VIEW_HOME);
	lv_obj_t *list;
	lv_obj_t *item;

	(void)aux_m3_section(page, _("Display mode"));
	list = aux_m3_list(page);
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
	(void)aux_m3_section(page, _("Display cutout"));
	list=aux_m3_list(page);
	if(settings_main.prefs.cutout_w&&settings_main.prefs.cutout_h)snprintf(
		line,sizeof(line),"%d, %d  %ux%u",(int)settings_main.prefs.cutout_x,
		(int)settings_main.prefs.cutout_y,(unsigned)settings_main.prefs.cutout_w,
		(unsigned)settings_main.prefs.cutout_h
	);
	else line[0]=0;
	item=aux_m3_list_item(list,NULL,_("Configure cutout"),line[0]?line:NULL);
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_edit_cutout,LV_EVENT_CLICKED,NULL);
	if(line[0]){
		item=aux_m3_list_item(list,NULL,_("Clear cutout"),NULL);
		lv_obj_add_event_cb(item,settings_clear_cutout,LV_EVENT_CLICKED,NULL);
	}
	(void)aux_m3_section(page,_("Performance"));
	list=aux_m3_list(page);
	item=aux_m3_list_item(list,NULL,_("Show FPS counter"),_("Display live frame rate overlay"));
	lv_obj_t*fps_switch=aux_m3_list_item_switch(item,settings_main.prefs.show_fps);
	lv_obj_add_event_cb(fps_switch,settings_show_fps_toggled,LV_EVENT_VALUE_CHANGED,NULL);
}

static void settings_page_backlight(lv_obj_t*root){
	char line[32];
	lv_obj_t*page=settings_page_begin(root,_("Backlight"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	lv_obj_t*item;
	settings_backlight_label(settings_main.prefs.brightness,line,sizeof(line));
	item=settings_static_item(list,LV_SYMBOL_IMAGE,_("Brightness"),line);
	(void)settings_step_button(item,LV_SYMBOL_MINUS,settings_brightness_step,NULL);
	(void)settings_step_button(item,LV_SYMBOL_PLUS,settings_brightness_step,(void*)1);
}

static void settings_page_pointer(lv_obj_t*root){
	char line[32];
	lv_obj_t*page=settings_page_begin(root,_("Pointer"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	lv_obj_t*item;
	snprintf(line,sizeof(line),"%u%%",(unsigned)settings_main.prefs.pointer_speed);
	item=settings_static_item(list,LV_SYMBOL_SETTINGS,_("Pointer speed"),line);
	(void)settings_step_button(item,LV_SYMBOL_MINUS,settings_pointer_speed_step,NULL);
	(void)settings_step_button(item,LV_SYMBOL_PLUS,settings_pointer_speed_step,(void*)1);
}

static void settings_page_nav(lv_obj_t *root)
{
	static const shell_prefs_nav navs[] = {
		SHELL_PREFS_NAV_BUTTONS,
		SHELL_PREFS_NAV_GESTURES,
	};
	lv_obj_t *page = settings_page_begin(root, _("Navigation"), SETTINGS_VIEW_HOME);
	lv_obj_t *list;
	lv_obj_t *item, *control;

	(void)aux_m3_section(page, _("Navigation mode"));
	list = aux_m3_list(page);
	for (size_t index = 0; index < sizeof(navs) / sizeof(navs[0]); index++)
		(void)settings_choice_with_cb(
			list, settings_nav_label(navs[index]), navs[index],
			settings_main.prefs.nav == navs[index],
			settings_nav_choice_clicked
		);
	(void)aux_m3_section(page, _("Gesture sensitivity"));
	list = aux_m3_list(page);
	for (uint32_t index = 0; index < 3; index++)
		(void)settings_choice_with_cb(
			list, settings_gesture_sensitivity_label(index), index,
			settings_main.prefs.gesture_sensitivity == index,
			settings_gesture_sensitivity_choice_clicked
		);
	(void)aux_m3_section(page, _("Gesture options"));
	list = aux_m3_list(page);
	{
		char edge[32];
		lv_obj_t*edge_item;
		snprintf(edge,sizeof(edge),"%u dp",(unsigned)settings_main.prefs.gesture_edge_width_dp);
		edge_item=settings_static_item(list,NULL,_("Gesture edge width"),edge);
		(void)settings_step_button(edge_item,LV_SYMBOL_MINUS,settings_shift_gesture_edge,NULL);
		(void)settings_step_button(edge_item,LV_SYMBOL_PLUS,settings_shift_gesture_edge,(void*)1);
	}
	item = aux_m3_list_item(list, NULL, _("Gesture bar"),
				_("Show home indicator at bottom"));
	control = aux_m3_list_item_switch(item, settings_main.prefs.gesture_handle_visible);
	lv_obj_add_event_cb(control, settings_gesture_handle_toggled,
			    LV_EVENT_VALUE_CHANGED, NULL);
	item = aux_m3_list_item(list, NULL, _("Immersive gestures"),
				_("Hide system bars in apps"));
	control = aux_m3_list_item_switch(item, settings_main.prefs.gesture_immersive);
	lv_obj_add_event_cb(control, settings_gesture_immersive_toggled,
			    LV_EVENT_VALUE_CHANGED, NULL);
}

static void settings_page_language(lv_obj_t*root){
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,_("Language"),SETTINGS_VIEW_HOME));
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

/* How much of a page's state each service source can change. */
static unsigned settings_page_dirty_mask(settings_view_id page){
	switch(page){
	case SETTINGS_VIEW_WIFI:return SETTINGS_DIRTY_WIFI;
	/* The passphrase page edits a snapshot; notifications must not rebuild it. */
	case SETTINGS_VIEW_WIFI_PASSWORD:return 0;
	case SETTINGS_VIEW_PERFORMANCE:return SETTINGS_DIRTY_DVFS|SETTINGS_DIRTY_RATE;
	case SETTINGS_VIEW_GOVERNOR:return SETTINGS_DIRTY_DVFS;
	case SETTINGS_VIEW_LOGGING:return SETTINGS_DIRTY_LOG_LEVEL|SETTINGS_DIRTY_LOG_SIZE;
	case SETTINGS_VIEW_LOG_LEVEL:return SETTINGS_DIRTY_LOG_LEVEL;
	case SETTINGS_VIEW_BOOT:return SETTINGS_DIRTY_BOOT;
	case SETTINGS_VIEW_FIRMWARE:return SETTINGS_DIRTY_SMBIOS;
	case SETTINGS_VIEW_SECURITY:return SETTINGS_DIRTY_SECRET;
	case SETTINGS_VIEW_STORAGE:return SETTINGS_DIRTY_DEVICES;
	case SETTINGS_VIEW_NOTIFICATIONS:
	case SETTINGS_VIEW_NOTIFICATION_CHANNEL:return SETTINGS_DIRTY_NOTIFICATIONS;
	default:return 0;
	}
}

/* Out of sight nothing draws the page; the window comes here again before it shows. */
static void settings_vibration_reopen(void){
	if(!settings_main.activity_hidden)settings_open(SETTINGS_VIEW_VIBRATION);
}

/* Brings the vibration page up to date with its window and its service. */
static void settings_vibration_sync(void){
	bool foreground,scanning;
	/* Even with nothing to draw on, or the descriptor stays ready and the loop never sleeps. */
	int changed=settings_vibration_poll();
	/* The pending draw reads the state as it is by then. */
	if(!settings_main.screen||settings_main.render_pending||settings_main.activity_hidden)return;
	/* That asks the window service, so only once an event says there may be news. */
	foreground=settings_main.vibration_window_changed?
		settings_vibration_foreground():settings_main.vibration_page_foreground;
	settings_main.vibration_window_changed=false;
	if(foreground!=settings_main.vibration_page_foreground){
		settings_main.vibration_page_foreground=foreground;
		if(!foreground)settings_vibration_stop_page();
		settings_open(SETTINGS_VIEW_VIBRATION);
	}
	scanning=settings_vibration_scanning();
	if(scanning!=settings_main.vibration_scanning){
		settings_main.vibration_scanning=scanning;
		settings_open(SETTINGS_VIEW_VIBRATION);
	}
	if(changed>0)settings_open(SETTINGS_VIEW_VIBRATION);
}

/*
 * The fds that tell the page on screen about changes, gathered into one for the
 * window loop. Each is listed only while its page reads it, so none stays ready.
 */
static int settings_watch_fds(void){
	settings_view_id page=settings_main.page;
	const int want[SETTINGS_WATCH_FDS]={
		settings_services_state()->bus,
		page==SETTINGS_VIEW_USB?settings_main.usb.bus:-1,
		page==SETTINGS_VIEW_BLUETOOTH?settings_main.bluetooth.bus:-1,
		page==SETTINGS_VIEW_HOME?settings_vibration_fd():-1,
	};
	if(settings_main.watch_fd>=0&&!memcmp(want,settings_main.watched,sizeof(want)))
		return settings_main.watch_fd;
	if(settings_main.watch_fd>=0)close(settings_main.watch_fd);
	if((settings_main.watch_fd=epoll_create1(EPOLL_CLOEXEC))<0)return -1;
	for(size_t index=0;index<SETTINGS_WATCH_FDS;index++){
		struct epoll_event event={.events=EPOLLIN};
		if(want[index]>=0&&epoll_ctl(settings_main.watch_fd,EPOLL_CTL_ADD,want[index],&event)<0){
			close(settings_main.watch_fd);
			return settings_main.watch_fd=-1;
		}
		settings_main.watched[index]=want[index];
	}
	return settings_main.watch_fd;
}

/* Reads what the services announced since the last turn. */
static void settings_service_update(void){
	int changed;
	bool reopen=false;
	if(!settings_main.screen)return;
	if(settings_main.page==SETTINGS_VIEW_HOME&&settings_vibration_poll()>0)reopen=true;
	if(settings_main.page==SETTINGS_VIEW_USB&&settings_gadget_refresh(&settings_main.usb))
		reopen=true;
	if(settings_main.page==SETTINGS_VIEW_BLUETOOTH&&
		settings_bluetooth_poll(&settings_main.bluetooth)>0)reopen=true;
	changed=settings_services_poll();
	if(changed>0&&(changed&(int)settings_page_dirty_mask(settings_main.page))){
		/* A pending rebuild would not read the source again. */
		if(settings_main.render_pending)settings_refresh_page(settings_main.page);
		reopen=true;
	}
	if(reopen)settings_open(settings_main.page);
}

/* Runs on every turn of the window loop; window events and the watched fds turn it. */
static int settings_window_turn(
	void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms
){
	(void)opaque;(void)window;(void)now_ms;(void)next_ms;
	if(settings_main.page==SETTINGS_VIEW_VIBRATION)settings_vibration_sync();
	else{
		settings_service_update();
		/* A page's bus is opened on its first read. */
		if(settings_main.watch_fd>=0&&settings_watch_fds()>=0)
			(void)aux_lv_window_set_wake_fd(settings_main.window,settings_main.watch_fd);
	}
	return 0;
}

/* Only a window that cannot be told looks around by itself. */
static void settings_service_tick(lv_timer_t*timer){
	(void)timer;
	if(settings_main.page!=SETTINGS_VIEW_VIBRATION)settings_service_update();
	else if(settings_main.screen&&!settings_main.render_pending)settings_vibration_sync();
}

/* The secret service announces no lock or migration state, so it is asked. */
static void settings_secret_tick(lv_timer_t*timer){
	(void)timer;
	if(!settings_main.screen||settings_main.render_pending)return;
	settings_services_refresh_secrets();
	settings_service_update();
}

/*
 * The window loop waits for what tells the page about changes; the vibration
 * page, out of focus, waits for the focus alone. The clock ticks while the date
 * page is open, the secret state is asked while its page is in front.
 */
static void settings_watch_page(void){
	bool vibration_page=settings_main.page==SETTINGS_VIEW_VIBRATION;
	bool clock=settings_main.page==SETTINGS_VIEW_DATETIME;
	int fd=vibration_page?settings_vibration_fd():settings_watch_fds();
	bool told=settings_main.window&&aux_lv_window_set_wake_fd(
		settings_main.window,vibration_page&&!settings_main.focused?-1:fd
	)==0&&fd>=0;
	if(told&&settings_main.service_timer){
		lv_timer_delete(settings_main.service_timer);
		settings_main.service_timer=NULL;
	}else if(!told&&!settings_main.service_timer)
		settings_main.service_timer=lv_timer_create(settings_service_tick,400,NULL);
	if(clock&&!settings_main.clock_timer)
		settings_main.clock_timer=lv_timer_create(settings_clock_update,1000,NULL);
	else if(!clock&&settings_main.clock_timer){
		lv_timer_delete(settings_main.clock_timer);
		settings_main.clock_timer=NULL;
	}
	bool secrets=settings_main.page==SETTINGS_VIEW_SECURITY&&settings_main.focused&&
		!settings_main.activity_paused&&settings_window_foreground();
	if(secrets&&!settings_main.secret_timer){
		/* Asked at once: it may have changed while nobody looked. */
		if((settings_main.secret_timer=lv_timer_create(settings_secret_tick,1000,NULL)))
			lv_timer_ready(settings_main.secret_timer);
	}else if(!secrets&&settings_main.secret_timer){
		lv_timer_delete(settings_main.secret_timer);
		settings_main.secret_timer=NULL;
	}
}

static void settings_page_datetime(lv_obj_t*root){
	static const struct{const char*label;int64_t seconds;}steps[]={
		{N_("Day"),86400},{N_("Hour"),3600},{N_("Minute"),60},
	};
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX],text[64];
	time_t now=time(NULL);
	struct tm local;
	int32_t zone=0;
	lv_obj_t*page=settings_page_begin(root,_("Date & time"),SETTINGS_VIEW_HOME);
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
	if(known)(void)settings_link(list,SETTINGS_ICON_GLOBE,_("Time zone"),label,SETTINGS_VIEW_TIMEZONE);
	(void)aux_m3_section(page,_("Set time"));
	list=aux_m3_list(page);
	for(size_t index=0;index<sizeof(steps)/sizeof(steps[0]);index++){
		item=settings_static_item(list,NULL,_(steps[index].label),NULL);
		(void)settings_step_button(item,LV_SYMBOL_MINUS,settings_shift_time,(void*)(intptr_t)-steps[index].seconds);
		(void)settings_step_button(item,LV_SYMBOL_PLUS,settings_shift_time,(void*)(intptr_t)steps[index].seconds);
	}
}

static void settings_page_timezone(lv_obj_t*root){
	char label[SETTINGS_DATETIME_ZONE_TEXT_MAX];
	int32_t current=0;
	bool known=settings_datetime_current_zone(&current)==0;
	lv_obj_t*list=aux_m3_list(settings_page_begin(root,_("Time zone"),SETTINGS_VIEW_DATETIME));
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
	lv_obj_t *page = settings_page_begin(root, _("Lock"),
					     SETTINGS_VIEW_SECURITY);
	lv_obj_t*list=aux_m3_list(page);
	lv_obj_t*item=aux_m3_list_item(list,SETTINGS_ICON_LOCK,_("Lock"),NULL);
	lv_obj_t*control=aux_m3_list_item_switch(item,settings_main.prefs.lock_enabled);
	char text[64];
	lv_obj_add_event_cb(control,settings_lock_toggled,LV_EVENT_VALUE_CHANGED,NULL);
	(void)aux_m3_section(page,_("Lock timeout"));
	list=aux_m3_list(page);
	settings_main.choose=settings_choose_idle_lock;
	current=settings_preferences_idle_lock_option_for_seconds(settings_main.prefs.idle_lock_sec);
	if(!current){
		snprintf(
			text,sizeof(text),"%u %s",(unsigned)settings_main.prefs.idle_lock_sec,
			settings_main.prefs.idle_lock_sec==1U?_("second"):_("seconds")
		);
		item=settings_choice(list,text,settings_main.prefs.idle_lock_sec,true);
		lv_obj_remove_flag(item,LV_OBJ_FLAG_CLICKABLE);
	}
	for(size_t index=0;index<settings_preferences_idle_lock_option_count();index++){
		option=settings_preferences_idle_lock_option_at(index);
		if(option)(void)settings_choice(list,_(option->label),option->seconds,option==current);
	}
	(void)aux_m3_section(page,"PIN");
	list=aux_m3_list(page);
	item=aux_m3_list_item(list,NULL,_("Set PIN"),NULL);
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_set_pin,LV_EVENT_CLICKED,NULL);
	if(has_pin){
		item=aux_m3_list_item(list,NULL,_("Clear PIN"),NULL);
		lv_obj_add_event_cb(item,settings_clear_pin,LV_EVENT_CLICKED,NULL);
	}
}

static const char*settings_pin_feedback_text(settings_pin_feedback feedback){
	switch(feedback){
	case SETTINGS_PIN_FEEDBACK_TOO_SHORT:return _("PIN must contain at least 4 digits");
	case SETTINGS_PIN_FEEDBACK_MISMATCH:return _("PINs do not match");
	default:return NULL;
	}
}

static void settings_page_pin(lv_obj_t*root){
	/* A bullet per digit typed; three bytes each in UTF-8. */
	char masked[SETTINGS_PIN_MAX_LENGTH*4U+1U];
	bool confirm=settings_main.pin.stage==SETTINGS_PIN_STAGE_CONFIRM;
	size_t length=strlen(settings_main.pin.input),used=0;
	lv_obj_t*page=settings_page_begin(
		root,confirm?_("Confirm PIN"):_("Enter new PIN"),SETTINGS_VIEW_LOCK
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
	settings_entry_actions(page,confirm?_("Save PIN"):_("Continue"));
}

static const char*settings_cutout_stage_text(settings_cutout_stage stage){
	switch(stage){
	case SETTINGS_CUTOUT_STAGE_X:return _("Cutout X position");
	case SETTINGS_CUTOUT_STAGE_Y:return _("Cutout Y position");
	case SETTINGS_CUTOUT_STAGE_WIDTH:return _("Cutout width");
	case SETTINGS_CUTOUT_STAGE_HEIGHT:return _("Cutout height");
	default:return _("Configure cutout");
	}
}

static const char*settings_cutout_feedback_text(settings_cutout_feedback feedback){
	switch(feedback){
	case SETTINGS_CUTOUT_FEEDBACK_REQUIRED:return _("A number is required");
	case SETTINGS_CUTOUT_FEEDBACK_RANGE:return _("Value is out of range");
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
		page,settings_main.cutout.stage==SETTINGS_CUTOUT_STAGE_HEIGHT?_("Apply"):_("Continue")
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
	(void)aux_lv_set_accessible_name(action, _("Refresh"));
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
	settings_page_information(root,_("Input devices"),settings_live_information_show_input);
}

static const char*settings_vibration_level(unsigned intensity){
	if(intensity<=35U)return _("Low");
	if(intensity<=75U)return _("Medium");
	return _("High");
}

static gui_size_class settings_vibration_size_class(void){
	gui_layout_metrics metrics;
	uint32_t width=0,height=0;
	if(settings_main.screen){
		aux_lv_window*window=lv_display_get_user_data(
			lv_obj_get_display(settings_main.screen));
		gui_window_client*client=window?aux_lv_window_client(window):NULL;
		gui_window_info info;
		if(client&&gui_window_client_get_info(client,&info)==0){
			width=info.width;
			height=info.height;
		}
		if(!width)width=(uint32_t)lv_obj_get_width(settings_main.screen);
		if(!height)height=(uint32_t)lv_obj_get_height(settings_main.screen);
	}
	if(gui_layout_measure(width,height,settings_effective_dpi(),&metrics)<0)
		return GUI_SIZE_CLASS_COMPACT;
	return metrics.width_class;
}

static bool settings_window_foreground(void){
	aux_lv_window*window;
	gui_window_client*client;
	gui_window_info info;
	if(!settings_main.screen)return false;
	window=lv_display_get_user_data(lv_obj_get_display(settings_main.screen));
	client=window?aux_lv_window_client(window):NULL;
	if(!client)return false;
	/* A covered window can stay visible and keep the focus. */
	if(client->activity&&client->activity!=WINDOW_ACTIVITY_RESUMED)return false;
	if(gui_window_client_get_info(client,&info)<0)return false;
	return !!(info.flags&WINDOW_CREATE_VISIBLE)&&info.focused;
}

static bool settings_vibration_foreground(void){
	bool foreground=settings_main.page==SETTINGS_VIEW_VIBRATION&&
		settings_main.focused&&settings_window_foreground();
	__atomic_store_n(&vibration_foreground_cached,foreground,__ATOMIC_RELEASE);
	return foreground;
}

static lv_obj_t*settings_vibration_group(lv_obj_t*parent,const char*title){
	lv_obj_t*card=aux_m3_card(parent,AUX_M3_CARD_OUTLINED);
	(void)aux_m3_section(card,title);
	return aux_m3_list(card);
}

static void settings_page_vibration(lv_obj_t*root){
	static const unsigned intensities[]={30,60,100};
	const unsigned current=settings_vibration_intensity();
	gui_size_class size=settings_vibration_size_class();
	lv_obj_t*page=settings_page_begin(root,_("Vibration test"),SETTINGS_VIEW_HOME);
	lv_obj_t*list,*columns=NULL,*controls;
	unsigned inset=size==GUI_SIZE_CLASS_EXPANDED?32U:
		size==GUI_SIZE_CLASS_MEDIUM?24U:16U;
	lv_obj_set_style_pad_hor(page,aux_m3_dp(16U+inset),0);
	lv_obj_set_style_pad_top(page,aux_m3_dp(inset),0);
	lv_obj_set_style_pad_bottom(page,aux_m3_dp(16U+inset),0);
	if(!settings_vibration_foreground()){
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_WARNING,_("Unavailable"),
			_("Vibration test requires the foreground window."));
		return;
	}
	if(settings_vibration_scanning()){
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_REFRESH,_("Checking"),
			_("Searching for compatible vibration devices."));
		return;
	}
	if(!settings_vibration_active()){
		int error=settings_vibration_error();
		bool available=settings_vibration_available();
		bool failed=settings_vibration_probe_error()||
			settings_vibration_open_error()||
			settings_vibration_operation_error();
		char reason[SETTINGS_DETAIL_MAX];
		const char*detail;
		settings_error_text(reason,sizeof(reason),error);
		if(available&&!error){
			list=aux_m3_list(page);
			(void)settings_static_item(list,LV_SYMBOL_PLAY,_("Available"),
				_("Device is ready. Retry to open it."));
			(void)settings_static_item(list,LV_SYMBOL_PLAY,_("Device"),
				settings_vibration_device_name());
			(void)settings_action_item(
				list,LV_SYMBOL_REFRESH,_("Retry vibration test"),
				_("Open a fresh foreground session."),_("Retry"),
				settings_vibration_retry_clicked,NULL
			);
			return;
		}
		if(!available)detail=!failed||!error?
			_("No input device publishes FF_RUMBLE over ipcbus."):reason;
		else detail=reason;
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_WARNING,_("Unavailable"),detail);
		if(available||failed||(error&&error!=ENODEV))(void)settings_action_item(
			list,LV_SYMBOL_REFRESH,_("Vibration unavailable"),detail,
			_("Retry"),settings_vibration_retry_clicked,NULL
		);
		return;
	}
	if(size!=GUI_SIZE_CLASS_COMPACT){
		columns=aux_m3_card(page,AUX_M3_CARD_FILLED);
		lv_obj_set_flex_flow(columns,LV_FLEX_FLOW_ROW);
		lv_obj_set_style_pad_column(columns,aux_m3_dp(16),0);
		lv_obj_set_style_pad_all(columns,aux_m3_dp(16),0);
		controls=settings_vibration_group(columns,_("Intensity"));
		lv_obj_set_width(lv_obj_get_parent(controls),LV_PCT(50));
		lv_obj_set_flex_grow(lv_obj_get_parent(controls),1);
		(void)settings_static_item(controls,LV_SYMBOL_PLAY,_("Device"),
			settings_vibration_device_name());
		list=controls;
	}else{
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_PLAY,_("Device"),
			settings_vibration_device_name());
		(void)aux_m3_section(page,_("Intensity"));
		list=aux_m3_list(page);
	}
	settings_main.choose=settings_choose_vibration_intensity;
	for(size_t index=0;index<sizeof(intensities)/sizeof(intensities[0]);index++)
		(void)settings_choice(list,settings_vibration_level(intensities[index]),
			intensities[index],current==intensities[index]);
	if(columns){
		list=settings_vibration_group(columns,_("Tests"));
		lv_obj_set_width(lv_obj_get_parent(list),LV_PCT(50));
		lv_obj_set_flex_grow(lv_obj_get_parent(list),1);
	}else{
		(void)aux_m3_section(page,_("Tests"));
		list=aux_m3_list(page);
	}
	(void)settings_action_item(list,LV_SYMBOL_PLAY,_("Single vibration"),
		_("A short pulse at the selected intensity."),_("Single test"),
		settings_vibration_single_clicked,NULL);
	(void)settings_action_item(list,LV_SYMBOL_LOOP,_("Pulse pattern"),
		_("Three pulses with a pause between them."),_("Pattern test"),
		settings_vibration_pattern_clicked,NULL);
}

static void settings_page_network(lv_obj_t*root){
	settings_page_information(root,_("Network"),settings_live_information_show_network);
}

static void settings_page_system(lv_obj_t*root){
	settings_page_information(root,_("System"),settings_live_information_show_system);
}

static bool bt_bool(const ipcbus_value*v,const char*name){
	bool value=false;ipcbus_value_as_bool(ipcbus_value_get(v,name),&value);return value;
}

static unsigned bt_int(const ipcbus_value*v,const char*name){
	int64_t value=0;ipcbus_value_as_int(ipcbus_value_get(v,name),&value);return value<0?0:(unsigned)value;
}

static const char*bt_string(const ipcbus_value*v,const char*name){
	return ipcbus_value_as_string(ipcbus_value_get(v,name),NULL);
}

static unsigned settings_bt_draft(const char*key){
	unsigned empty=UINT_MAX;
	for(unsigned i=0;i<ARRAY_SIZE(settings_main.bt_drafts);i++){
		if(!strcmp(settings_main.bt_drafts[i].key,key))return i;
		if(!settings_main.bt_drafts[i].key[0])empty=i;
	}
	if(empty!=UINT_MAX)strlcpy(settings_main.bt_drafts[empty].key,key,sizeof(settings_main.bt_drafts[empty].key));
	return empty;
}

static void settings_bt_remember(void){
	lv_group_t*group;
	lv_obj_t*focus;
	if(settings_main.shown!=SETTINGS_VIEW_BLUETOOTH)return;
	settings_main.bt_focus[0]=0;
	settings_main.bt_focus_connection=0;
	settings_main.bt_focus_pair=false;
	settings_main.bt_focus_keyboard=false;
	group=lv_group_get_default();
	focus=group?lv_group_get_focused(group):NULL;
	if(focus==settings_main.bt_back){
		strlcpy(settings_main.bt_focus,"toolbar|back",sizeof(settings_main.bt_focus));
		settings_main.bt_focus_entry=false;
	}else if(focus==settings_main.bt_refresh){
		strlcpy(settings_main.bt_focus,"toolbar|refresh",sizeof(settings_main.bt_focus));
		settings_main.bt_focus_entry=false;
	}
	for(unsigned i=0;i<settings_main.bt_count;i++){
		lv_obj_t*item=settings_main.bt_actions[i].item,*entry=settings_main.bt_actions[i].entry;
		lv_obj_t*keyboard=settings_main.bt_actions[i].keyboard;
		if(entry){
			unsigned d=settings_bt_draft(settings_main.bt_actions[i].key);
			if(d!=UINT_MAX)strlcpy(settings_main.bt_drafts[d].text,lv_textarea_get_text(entry),sizeof(settings_main.bt_drafts[d].text));
		}
		lv_group_t*group=lv_obj_get_group(item);
		lv_obj_t*focus=group?lv_group_get_focused(group):NULL;
		if(focus&&(focus==item||focus==entry||focus==keyboard)){
			strlcpy(settings_main.bt_focus,settings_main.bt_actions[i].key,sizeof(settings_main.bt_focus));
			settings_main.bt_focus_entry=focus==entry;
			settings_main.bt_focus_keyboard=focus==keyboard;
			if(focus==keyboard)settings_main.bt_focus_key=lv_keyboard_get_selected_button(keyboard);
			settings_main.bt_focus_connection=settings_main.bt_actions[i].connection;
			settings_main.bt_focus_pair=!strcmp(settings_main.bt_actions[i].method,"Pair");
		}
	}
}

static lv_obj_t*settings_bt_find_focus(void){
	if(settings_main.page!=SETTINGS_VIEW_BLUETOOTH||!settings_main.bt_focus[0])return NULL;
	if(!strcmp(settings_main.bt_focus,"toolbar|back"))return settings_main.bt_back;
	if(!strcmp(settings_main.bt_focus,"toolbar|refresh"))return settings_main.bt_refresh;
	if(settings_main.bt_focus_pair&&settings_main.bt_focus_connection)
		for(unsigned i=0;i<settings_main.bt_count;i++)
			if(settings_main.bt_actions[i].connection==settings_main.bt_focus_connection&&
				!strcmp(settings_main.bt_actions[i].method,"UserConfirmReply")&&
				settings_main.bt_actions[i].args&&
				bt_bool(settings_main.bt_actions[i].args,"Accept"))
				return settings_main.bt_actions[i].entry?:settings_main.bt_actions[i].item;
	for(unsigned i=0;i<settings_main.bt_count;i++)if(!strcmp(settings_main.bt_focus,settings_main.bt_actions[i].key)){
		lv_obj_t*keyboard=settings_main.bt_actions[i].keyboard;
		if(settings_main.bt_focus_keyboard&&keyboard){
			lv_buttonmatrix_set_selected_button(keyboard,settings_main.bt_focus_key);
			return keyboard;
		}
		return settings_main.bt_focus_entry?settings_main.bt_actions[i].entry:settings_main.bt_actions[i].item;
	}
	return NULL;
}

static void settings_bt_clear(void){
	for(unsigned i=0;i<settings_main.bt_count;i++)ipcbus_value_free(settings_main.bt_actions[i].args);
	settings_main.bt_count=0;
	settings_main.bt_back=NULL;
	settings_main.bt_refresh=NULL;
}

static void settings_bt_clicked(lv_event_t*event){
	lv_obj_t*item=lv_event_get_current_target(event);
	unsigned i;
	for(i=0;i<settings_main.bt_count;i++)
		if(settings_main.bt_actions[i].item==item)break;
	if(i>=settings_main.bt_count){
		item=lv_event_get_user_data(event);
		for(i=0;i<settings_main.bt_count;i++)
			if(settings_main.bt_actions[i].item==item)break;
	}
	if(i>=settings_main.bt_count)return;
	if(settings_main.bt_actions[i].entry){
		const char*text=lv_textarea_get_text(settings_main.bt_actions[i].entry);
		if(strlen(text)!=6){snprintf(settings_main.status,sizeof(settings_main.status),"%s",_("Enter six digits"));settings_open(SETTINGS_VIEW_BLUETOOTH);return;}
		ipcbus_value_set(settings_main.bt_actions[i].args,"Passkey",ipcbus_value_int(strtoul(text,NULL,10)));
	}
	if(settings_bluetooth_call(&settings_main.bluetooth,settings_main.bt_actions[i].adapter,
		settings_main.bt_actions[i].method,settings_main.bt_actions[i].args)<0)
		snprintf(settings_main.status,sizeof(settings_main.status),"%s",strerror(errno));
	else settings_main.status[0]=0;
	settings_open(SETTINGS_VIEW_BLUETOOTH);
}

static unsigned settings_bt_action(lv_obj_t*list,const char*label,const char*supporting,
	const char*adapter,const char*method,ipcbus_value*args){
	unsigned i=settings_main.bt_count;
	if(i>=ARRAY_SIZE(settings_main.bt_actions)){ipcbus_value_free(args);return UINT_MAX;}
	settings_main.bt_count++;
	settings_main.bt_actions[i].method=method;settings_main.bt_actions[i].args=args;settings_main.bt_actions[i].entry=NULL;
	settings_main.bt_actions[i].keyboard=NULL;
	strlcpy(settings_main.bt_actions[i].adapter,adapter,sizeof(settings_main.bt_actions[i].adapter));
	const ipcbus_value*d=settings_main.bt_device;int64_t connection=0;
	if(d)ipcbus_value_as_int(ipcbus_value_get(d,"Connection"),&connection);
	settings_main.bt_actions[i].connection=connection;
	snprintf(settings_main.bt_actions[i].key,sizeof(settings_main.bt_actions[i].key),"%s|%s|%s|%u|%u|%lld|%u",
		adapter,method,d&&!connection?(bt_string(d,"Identity")?:bt_string(d,"Address")?:""):"",
		d&&!connection?bt_int(d,"IdentityAddressType"):0,d?bt_bool(d,"LE"):0,
		(long long)connection,args&&ipcbus_value_type(args)==IPCBUS_TYPE_MAP?bt_bool(args,"Accept"):0);
	lv_obj_t*item=aux_m3_list_item(list,NULL,label,supporting);
	settings_main.bt_actions[i].item=item;
	lv_obj_add_event_cb(item,settings_bt_clicked,LV_EVENT_CLICKED,item);
	return i;
}

static ipcbus_value*settings_bt_connection(const ipcbus_value*device){
	int64_t serial=0;ipcbus_value_as_int(ipcbus_value_get(device,"Connection"),&serial);
	ipcbus_value*args=ipcbus_value_map();ipcbus_value_set(args,"Handle",ipcbus_value_int(bt_int(device,"Handle")));
	ipcbus_value_set(args,"Connection",ipcbus_value_int(serial));return args;
}

static void settings_page_bluetooth(lv_obj_t*root){
	settings_bluetooth*bt=&settings_main.bluetooth;
	settings_bt_clear();
	settings_main.bt_device=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(settings_main.bt_drafts);i++)settings_main.bt_drafts[i].used=false;
	lv_obj_t*page=settings_page_begin(root,_("Bluetooth"),SETTINGS_VIEW_HOME);
	lv_obj_t*bar=lv_obj_get_child(root,0),*action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	settings_main.bt_refresh=action;
	(void)aux_lv_set_accessible_name(action, _("Refresh"));
	lv_obj_add_event_cb(action,settings_redraw_clicked,LV_EVENT_CLICKED,NULL);
	if (settings_bluetooth_refresh(bt) < 0) {
		lv_obj_t *list = aux_m3_list(page);

		(void)settings_static_item(list, LV_SYMBOL_BLUETOOTH,
					   _("Bluetooth is unavailable"),
					   _("No Bluetooth service is published over ipcbus."));
		return;
	}
	if (bt_int(bt->state, "StoreError")) {
		lv_obj_t *list = aux_m3_list(page);

		(void)settings_static_item(
			list, LV_SYMBOL_WARNING, _("Temporary pairing storage"),
			_("Bonds are kept until restart while secure storage is unavailable.")
		);
	}
	{
		ipcbus_value *adapters = ipcbus_value_get(bt->state, "Adapters");

		if (!ipcbus_value_count(adapters)) {
			lv_obj_t *list = aux_m3_list(page);

			(void)settings_static_item(list, LV_SYMBOL_BLUETOOTH,
						   _("No Bluetooth adapter"),
						   _("No Bluetooth radio was detected."));
		}
		for (size_t i = 0; i < ipcbus_value_count(adapters); i++) {
			const ipcbus_value *a = ipcbus_value_at(adapters, i);
			const char *path = bt_string(a, "Path");

			if (!path)
				continue;
			(void)aux_m3_section(page, bt_string(a, "Address") ?: _("Bluetooth adapter"));
			lv_obj_t *list = aux_m3_list(page);

			settings_bt_action(list, bt_bool(a, "Powered") ? _("Turn off") : _("Turn on"),
					   NULL, path, "SetPowered",
					   ipcbus_value_bool(!bt_bool(a, "Powered")));
			settings_bt_action(list, bt_bool(a, "Blocked") ? _("Unblock radio") : _("Block radio"),
					   NULL, path, "SetBlocked",
					   ipcbus_value_bool(!bt_bool(a, "Blocked")));
			if (bt_bool(a, "Powered")) {
				settings_bt_action(list, _("Find devices"), NULL, path,
						   "StartDiscovery", NULL);
				settings_bt_action(list, _("Stop discovery"), NULL, path,
						   "StopDiscovery", NULL);
				settings_bt_action(list,
						   bt_bool(a, "Connectable") ?
						   _("Stop accepting connections") :
						   _("Allow incoming connections"),
						   NULL, path, "SetConnectable",
						   ipcbus_value_bool(!bt_bool(a, "Connectable")));
			}
		}
	}
	const ipcbus_value*devices=ipcbus_value_get(bt->state,"Devices");
	for(size_t i=0;i<ipcbus_value_count(devices);i++){
		const ipcbus_value*d=ipcbus_value_at(devices,i);
		settings_main.bt_device=d;
		const char*path=bt_string(d,"Adapter"),*address=bt_string(d,"Address"),*prompt=bt_string(d,"Prompt");
		char action_label[96];
		if(!path||!address)continue;
		(void)aux_m3_section(page,address);lv_obj_t*list=aux_m3_list(page);
		ipcbus_value*args;
		if(bt_bool(d,"Connected")){
			snprintf(action_label,sizeof(action_label),"%s (%s)",_("Disconnect"),address);
			settings_bt_action(list,action_label,bt_bool(d,"Ready")?_("Input device ready"):_("Connected"),path,"Disconnect",settings_bt_connection(d));
			args=settings_bt_connection(d);ipcbus_value_set(args,"MITM",ipcbus_value_bool(true));
			snprintf(action_label,sizeof(action_label),"%s (%s)",_("Pair"),address);
			settings_bt_action(list,action_label,bt_bool(d,"Paired")?_("Bonded"):NULL,path,"Pair",args);
		}else{
			args=ipcbus_value_map();ipcbus_value_set(args,"Address",ipcbus_value_string(address));
			ipcbus_value_set(args,"LE",ipcbus_value_bool(bt_bool(d,"LE")));ipcbus_value_set(args,"AddressType",ipcbus_value_int(bt_int(d,"AddressType")));
			snprintf(action_label,sizeof(action_label),"%s (%s)",_("Connect"),address);
			settings_bt_action(list,action_label,bt_bool(d,"Paired")?_("Bonded"):NULL,path,"Connect",args);
		}
		if(!prompt||!*prompt)continue;
		char number[80],confirm[96];snprintf(number,sizeof(number),_("Pairing code: %06u"),bt_int(d,"Value"));
		if(!strcmp(prompt,"PasskeyNotify")){(void)aux_m3_text(page,AUX_M3_TEXT_BODY,number);continue;}
		settings_main.confirming=true;
		snprintf(confirm,sizeof(confirm),"%s (%s)",_("Confirm pairing"),address);
		args=settings_bt_connection(d);ipcbus_value_set(args,"Accept",ipcbus_value_bool(true));
		unsigned index=settings_bt_action(list,confirm,!strcmp(prompt,"UserConfirmRequest")?number:_("Enter the code shown on the device"),path,"UserConfirmReply",args);
		if(!strcmp(prompt,"UserPasskeyRequest")&&index!=UINT_MAX){
			lv_obj_t*entry=lv_textarea_create(page);lv_textarea_set_one_line(entry,true);lv_textarea_set_accepted_chars(entry,"0123456789");lv_textarea_set_max_length(entry,6);
			lv_group_t*group=lv_obj_get_group(settings_main.bt_actions[index].item);
			if(!group)group=lv_group_get_default();
			if(group){lv_obj_add_flag(entry,LV_OBJ_FLAG_SCROLL_ON_FOCUS);lv_group_add_obj(group,entry);}
			settings_main.bt_actions[index].entry=entry;
			unsigned draft=settings_bt_draft(settings_main.bt_actions[index].key);
			if(draft!=UINT_MAX){settings_main.bt_drafts[draft].used=true;lv_textarea_set_text(entry,settings_main.bt_drafts[draft].text);}
			lv_obj_t*keyboard=lv_keyboard_create(page);lv_keyboard_set_mode(keyboard,LV_KEYBOARD_MODE_NUMBER);lv_keyboard_set_textarea(keyboard,entry);
			settings_main.bt_actions[index].keyboard=keyboard;
		}
		args=settings_bt_connection(d);ipcbus_value_set(args,"Accept",ipcbus_value_bool(false));
		settings_bt_action(list,_("Reject pairing"),NULL,path,"UserConfirmReply",args);
	}
	settings_main.bt_device=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(settings_main.bt_drafts);i++)if(!settings_main.bt_drafts[i].used)
		explicit_bzero(&settings_main.bt_drafts[i],sizeof(settings_main.bt_drafts[i]));
}

static void settings_page_about(lv_obj_t *root)
{
	lv_obj_t *page = settings_page_begin(root, _("About"), SETTINGS_VIEW_HOME);
	lv_obj_t *card = aux_m3_card(page, AUX_M3_CARD_FILLED);
	lv_obj_t *list, *text;
	const settings_system_info *info;
	char line[160];

	(void)settings_model_refresh(&settings_main.information.model, SETTINGS_PAGE_SYSTEM);
	info = &settings_main.information.model.system;
	(void)aux_m3_text(card, AUX_M3_TEXT_TITLE, _("AuxiliaryOS"));
	snprintf(line, sizeof(line), "%s %s",
		 info->sysname[0] ? info->sysname : "AuxiliaryOS",
		 info->release[0] ? info->release : "");
	text = aux_m3_text(card, AUX_M3_TEXT_BODY_SMALL, line);
	lv_obj_set_width(text, LV_PCT(100));
	lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
	aux_m3_text_set_variant(text);
	list = aux_m3_list(page);
	settings_fact(list, _("Architecture"), info->machine[0] ? info->machine : "--");
	settings_fact(list, _("Hostname"), info->nodename[0] ? info->nodename : "--");
	settings_fact(list, _("Processor"), info->cpu_name[0] ? info->cpu_name : "--");
}

static void settings_page_wifi(lv_obj_t*root){
	settings_wifi*wifi=&settings_services_state()->wifi;
	char headline[96],supporting[192],frequency[32];
	lv_obj_t*page=settings_page_begin(root,_("Wi-Fi"),SETTINGS_VIEW_HOME);
	lv_obj_t*list;
	if(!wifi->present){
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_WIFI,_("Wi-Fi service unavailable"),
			_("No wireless interface is published over ipcbus."));
		return;
	}
	list=aux_m3_list(page);
	if(wifi->valid){
		snprintf(headline,sizeof(headline),"%s: %s",
			wifi->interface[0]?wifi->interface:_("Wi-Fi"),
			settings_wifi_state_label(wifi->state));
		snprintf(supporting,sizeof(supporting),"%s%s%s",
			settings_wifi_auth_label(wifi->authentication),
			wifi->ssid[0]?" · ":"",wifi->ssid);
		(void)settings_static_item(list,LV_SYMBOL_WIFI,headline,supporting);
	}
	if(wifi->valid&&wifi->error){
		int error=wifi->error>0&&wifi->error<4096?(int)wifi->error:EIO;
		snprintf(supporting,sizeof(supporting),_("Connect failed: %s"),strerror(error));
		(void)settings_static_item(list,LV_SYMBOL_WARNING,_("Connection error"),supporting);
	}
	(void)settings_action_item(list,LV_SYMBOL_REFRESH,_("Scan for networks"),
		wifi->scanning?_("Scanning..."):_("Look for nearby access points."),
		_("Scan"),settings_wifi_scan_clicked,NULL);
	if(settings_wifi_connection_active(wifi))(void)settings_action_item(
		list,LV_SYMBOL_CLOSE,_("Disconnect"),
		_("Release the current wireless connection."),_("Disconnect"),
		settings_wifi_disconnect_clicked,NULL
	);
	(void)aux_m3_section(page,_("Networks"));
	list=aux_m3_list(page);
	/* Earlier results stay listed while a scan runs. */
	if(wifi->scanning&&(!wifi->results_valid||!wifi->count)){
		(void)settings_static_item(list,LV_SYMBOL_REFRESH,_("Scanning..."),NULL);
	}else if(!wifi->results_valid){
		(void)settings_static_item(list,LV_SYMBOL_WIFI,_("No scan results"),
			_("Start a scan to find nearby networks."));
	}else if(!wifi->count){
		(void)settings_static_item(list,LV_SYMBOL_WIFI,_("No networks found"),NULL);
	}else for(size_t index=0;index<wifi->count;index++){
		const settings_wifi_ap*ap=&wifi->aps[index];
		lv_obj_t*item;
		snprintf(headline,sizeof(headline),"%s",ap->ssid[0]?ap->ssid:_("Hidden network"));
		snprintf(frequency,sizeof(frequency),"%lld MHz",(long long)ap->frequency);
		snprintf(supporting,sizeof(supporting),"%s, %s, %lld dBm",
			settings_wifi_security_label(ap->security),frequency,
			(long long)(ap->signal_mbm/100));
		item=aux_m3_list_item(list,LV_SYMBOL_WIFI,headline,supporting);
		if(!ap->open)
			(void)aux_m3_list_item_value(item,SETTINGS_ICON_LOCK);
		(void)aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,settings_wifi_ap_clicked,LV_EVENT_CLICKED,
			(void*)(uintptr_t)index);
	}
}

static void settings_page_wifi_password(lv_obj_t*root){
	const settings_wifi_ap*ap=&settings_main.selected_ap;
	bool sae=!strcmp(ap->security,"sae");
	char title[96];
	lv_obj_t*page,*list,*row,*button,*field,*input,*help,*keyboard;
	snprintf(title,sizeof(title),_("Connect to %s"),ap->ssid[0]?ap->ssid:_("Wi-Fi network"));
	page=settings_page_begin(root,title,SETTINGS_VIEW_WIFI);
	list=aux_m3_list(page);
	(void)settings_static_item(list,ap->open?LV_SYMBOL_WIFI:SETTINGS_ICON_LOCK,
		ap->ssid[0]?ap->ssid:_("Hidden network"),settings_wifi_security_label(ap->security));
	field=aux_m3_text_field(page,_("Passphrase"),
		sae?_("1 to 255 bytes"):_("8 to 63 characters or 64 hex digits"));
	lv_obj_set_style_max_width(field,aux_m3_dp(480),0);
	settings_main.password_input=aux_m3_text_field_input(field);
	input=settings_main.password_input;
	lv_textarea_set_password_mode(input,true);
	lv_textarea_set_password_show_time(input,0);
	lv_textarea_set_max_length(input,sae?255U:64U);
	lv_textarea_set_text(input,settings_main.password);
	lv_obj_add_event_cb(input,settings_password_deleted,LV_EVENT_DELETE,NULL);
	lv_obj_add_event_cb(input,settings_password_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_add_event_cb(input,settings_password_submit,LV_EVENT_READY,NULL);
	lv_obj_set_style_anim_duration(input,0,LV_PART_CURSOR);
	lv_obj_set_style_anim_duration(input,0,LV_PART_CURSOR|LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(input,0,LV_PART_CURSOR|LV_STATE_FOCUSED|LV_STATE_FOCUS_KEY);
	help=aux_m3_text(page,AUX_M3_TEXT_BODY_SMALL,sae?
		_("WPA3 accepts a password of 1 to 255 UTF-8 bytes."):
		_("WPA2 uses a passphrase of 8 to 63 UTF-8 bytes or a 64-digit hexadecimal PSK."));
	aux_m3_text_set_variant(help);
	row=lv_obj_create(page);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(row,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row,aux_m3_dp(8),0);
	button=aux_m3_button(row,AUX_M3_BUTTON_TEXT,NULL,_("Cancel"));
	if(lv_group_get_default())lv_group_add_obj(lv_group_get_default(),button);
	lv_obj_add_event_cb(button,settings_back_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_button(row,AUX_M3_BUTTON_FILLED,NULL,_("Connect"));
	if(lv_group_get_default())lv_group_add_obj(lv_group_get_default(),button);
	lv_obj_add_event_cb(button,settings_password_submit,LV_EVENT_CLICKED,NULL);
	/* The shell's keyboard types injected keys, which this page refuses. */
	keyboard=lv_keyboard_create(page);
	lv_obj_set_size(keyboard,LV_PCT(100),aux_m3_dp(186));
	lv_keyboard_set_textarea(keyboard,input);
	lv_group_focus_obj(input);
}

static void settings_page_performance(lv_obj_t*root){
	settings_services*services=settings_services_state();
	char headline[64],supporting[160],current[32],minimum[32],maximum[32];
	lv_obj_t*page=settings_page_begin(root,_("Performance"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	if(!services->dvfs_count){
		(void)settings_static_item(list,LV_SYMBOL_SETTINGS,_("No DVFS policies"),
			_("No CPU or device frequency policy is published over ipcbus."));
		return;
	}
	for(size_t index=0;index<services->dvfs_count;index++){
		const settings_dvfs_policy*policy=&services->dvfs[index];
		lv_obj_t*item;
		settings_frequency(current,sizeof(current),policy->current);
		settings_frequency(minimum,sizeof(minimum),policy->min);
		settings_frequency(maximum,sizeof(maximum),policy->max);
		snprintf(headline,sizeof(headline),"%s %s",
			policy->devfreq?_("Device"):_("CPU policy"),policy->device);
		snprintf(supporting,sizeof(supporting),"%s, %s (%s-%s)",
			policy->governor,current,minimum,maximum);
		item=aux_m3_list_item(list,LV_SYMBOL_SETTINGS,headline,supporting);
		(void)aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,settings_governor_clicked,LV_EVENT_CLICKED,
			(void*)(uintptr_t)index);
	}
}

static void settings_page_governor(lv_obj_t*root){
	settings_services*services=settings_services_state();
	const settings_dvfs_policy*policy;
	lv_obj_t*page,*list;
	if(settings_main.selected_policy>=services->dvfs_count){
		page=settings_page_begin(root,_("Governor"),SETTINGS_VIEW_PERFORMANCE);
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_SETTINGS,_("Policy unavailable"),NULL);
		return;
	}
	policy=&services->dvfs[settings_main.selected_policy];
	page=settings_page_begin(root,_("Governor"),SETTINGS_VIEW_PERFORMANCE);
	list=aux_m3_list(page);
	settings_main.governor_count=0;
	for(size_t index=0;
		index<sizeof(settings_main.governor_choices)/sizeof(settings_main.governor_choices[0]);
		index++)if(settings_services_governor_at(
			policy,index,settings_main.governor_choices[index],
			sizeof(settings_main.governor_choices[index])
		))settings_main.governor_count++;
	if(!settings_main.governor_count){
		(void)settings_static_item(list,LV_SYMBOL_SETTINGS,_("No governors available"),NULL);
		return;
	}
	settings_main.choose=settings_choose_governor;
	for(size_t index=0;index<settings_main.governor_count;index++)(void)settings_choice(
		list,settings_main.governor_choices[index],index,
		!strcmp(policy->governor,settings_main.governor_choices[index])
	);
}

static void settings_page_logging(lv_obj_t*root){
	settings_services*services=settings_services_state();
	char line[64];
	lv_obj_t*page=settings_page_begin(root,_("Logging"),SETTINGS_VIEW_HOME);
	lv_obj_t*list,*item;
	if(!services->log_present){
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_LIST,_("Logging service unavailable"),
			_("No log service is published over ipcbus."));
		return;
	}
	list=aux_m3_list(page);
	item=aux_m3_list_item(list,LV_SYMBOL_LIST,_("System log level"),
		settings_log_level_label(services->level));
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_log_level_clicked,LV_EVENT_CLICKED,NULL);
	item=aux_m3_list_item(list,LV_SYMBOL_LIST,_("Console log level"),
		settings_log_level_label(services->console_level));
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item,settings_log_level_clicked,LV_EVENT_CLICKED,(void*)1);
	snprintf(line,sizeof(line),"%d",services->log_size);
	(void)settings_static_item(list,LV_SYMBOL_DIRECTORY,_("Used entries"),line);
	snprintf(line,sizeof(line),"%d",services->log_capacity);
	(void)settings_static_item(list,LV_SYMBOL_DIRECTORY,_("Capacity"),line);
}

static void settings_page_log_level(lv_obj_t*root){
	settings_services*services=settings_services_state();
	int selected=settings_main.log_console_level?services->console_level:services->level;
	unsigned count=settings_main.log_console_level?5U:9U;
	lv_obj_t*page=settings_page_begin(
		root,settings_main.log_console_level?_("Console log level"):_("System log level"),
		SETTINGS_VIEW_LOGGING
	);
	lv_obj_t*list=aux_m3_list(page);
	if(!services->log_present){
		(void)settings_static_item(list,LV_SYMBOL_LIST,_("Logging service unavailable"),NULL);
		return;
	}
	settings_main.choose=settings_choose_log_level;
	for(unsigned level=0;level<count;level++)(void)settings_choice(
		list,settings_log_level_label((int)level),level,selected==(int)level
	);
}

static void settings_page_boot(lv_obj_t*root){
	settings_services*services=settings_services_state();
	char line[64];
	lv_obj_t*page=settings_page_begin(root,_("Boot entries"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	if(!services->boot_present){
		(void)settings_static_item(list,LV_SYMBOL_DRIVE,_("Boot manager unavailable"),
			_("No boot manager is published over ipcbus."));
		return;
	}
	snprintf(line, sizeof(line), _("Generation %llu"),
		 (unsigned long long)services->boot_generation);
	(void)settings_action_item(list, LV_SYMBOL_REFRESH, _("Rescan boot entries"), line,
		_("Rescan"), settings_boot_rescan_clicked, NULL);
	for(size_t index=0;index<services->boot_count;index++){
		const settings_boot_entry*entry=&services->boot[index];
		const char*detail=entry->detail[0]?entry->detail:entry->version;
		lv_obj_t*item=settings_static_item(list,LV_SYMBOL_DRIVE,
			entry->title[0]?entry->title:entry->id,detail[0]?detail:NULL);
		if(entry->bad)(void)aux_m3_list_item_value(item,_("Unavailable"));
	}
}

static void settings_page_firmware(lv_obj_t*root){
	settings_smbios*info=&settings_services_state()->smbios;
	char line[64];
	lv_obj_t*page=settings_page_begin(root,_("Firmware"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	if(!info->present){
		(void)settings_static_item(list,SETTINGS_ICON_DESKTOP,_("Firmware information unavailable"),
			_("No firmware table service is published over ipcbus."));
		return;
	}
	settings_fact(list,_("Source"),info->source);
	if(info->release_valid){
		snprintf(line,sizeof(line),"%u.%u",info->release_major,info->release_minor);
		settings_fact(list,_("BIOS release"),line);
	}
	snprintf(line,sizeof(line),_("%zu bytes"),info->table_size);
	settings_fact(list,_("Table size"),line);
	settings_fact(list,_("BIOS vendor"),info->bios_vendor);
	settings_fact(list,_("BIOS version"),info->bios_version);
	settings_fact(list,_("System vendor"),info->system_vendor);
	settings_fact(list,_("Product"),info->product);
	settings_fact(list,_("System version"),info->version);
	settings_fact(list,_("Serial number"),info->serial);
	settings_fact(list,_("Board vendor"),info->board_vendor);
	settings_fact(list,_("Board name"),info->board_name);
}

static const char*settings_secret_status(const settings_services*services){
	if(!services->secret_present)return _("Unavailable");
	if(services->secret_error==ENOKEY)return _("Locked");
	if(services->secret_error==ENOENT)return _("No key");
	if(services->secret_error)return strerror(services->secret_error);
	return _("Ready");
}

static void settings_page_security(lv_obj_t*root){
	settings_services*services=settings_services_state();
	lv_obj_t*page=settings_page_begin(root,_("Security"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	(void)settings_link(list,SETTINGS_ICON_LOCK,_("Lock screen"),
		settings_main.prefs.lock_enabled?_("Enabled"):_("Disabled"),SETTINGS_VIEW_LOCK);
	(void)settings_link(list, SETTINGS_ICON_LOCK, _("PIN"),
		settings_main.prefs.lock_pin_hash[0] ? _("Configured") : _("Not configured"),
		SETTINGS_VIEW_LOCK);
	(void)aux_m3_section(page,_("Secrets"));
	list=aux_m3_list(page);
	(void)settings_static_item(list,LV_SYMBOL_KEYBOARD,_("Secret service"),
		settings_secret_status(services));
	if(services->secret_migrating)(void)settings_static_item(
		list,LV_SYMBOL_WARNING,_("Secret migration pending"),
		_("Stored secrets will move to the protected store.")
	);
}

static void settings_page_storage(lv_obj_t*root){
	settings_services*services=settings_services_state();
	char line[64];
	lv_obj_t*page=settings_page_begin(root,_("Storage"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	if(services->blocks_present){
		snprintf(line,sizeof(line),"%lld",(long long)services->blocks);
		(void)settings_static_item(list,LV_SYMBOL_DIRECTORY,_("Block device generation"),line);
	}else (void)settings_static_item(list,LV_SYMBOL_DIRECTORY,_("Storage information unavailable"),
		_("No block device service is published over ipcbus."));
	(void)settings_link(list,LV_SYMBOL_DRIVE,_("Boot entries"),NULL,SETTINGS_VIEW_BOOT);
	(void)settings_link(list,SETTINGS_ICON_DESKTOP,_("Firmware"),NULL,SETTINGS_VIEW_FIRMWARE);
}

static void settings_page_notifications(lv_obj_t*root){
	settings_services*services=settings_services_state();
	notification_policy*policy=&services->notifications;
	char headline[NOTIFICATION_APP_MAX+NOTIFICATION_CATEGORY_MAX+8];
	char supporting[128];
	char mode_text[64];
	uintptr_t mode;
	lv_obj_t*page=settings_page_begin(root,_("Notifications"),SETTINGS_VIEW_HOME);
	lv_obj_t*list;
	if(!services->notifications_present){
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_BELL,_("Notification service unavailable"),
			services->notification_error==ENOENT||services->notification_error==ENOTSUP?
			_("No notification service is published over ipcbus."):
			services->notification_error?strerror(services->notification_error):
			_("No notification service is published over ipcbus."));
		return;
	}
	(void)aux_m3_section(page,_("Do not disturb"));
	list=aux_m3_list(page);
	settings_main.choose=settings_choose_dnd;
	mode=!policy->dnd?0U:policy->dnd_allow_critical?1U:2U;
	(void)settings_choice(list,_("Off"),0,mode==0);
	(void)settings_choice(list,_("Priority only"),1,mode==1);
	(void)settings_choice(list,_("Total silence"),2,mode==2);
	snprintf(mode_text, sizeof(mode_text), "%s: %s", _("Do not disturb"),
		 !policy->dnd ? _("Off") :
		 policy->dnd_allow_critical ? _("Priority only") : _("Total silence"));
	{
		lv_obj_t *caption = aux_m3_text(page, AUX_M3_TEXT_BODY_SMALL, mode_text);

		lv_obj_set_style_pad_left(caption, aux_m3_dp(16), 0);
		aux_m3_text_set_variant(caption);
	}
	(void)aux_m3_section(page,_("Channels"));
	list=aux_m3_list(page);
	if(!policy->count){
		(void)settings_static_item(list,LV_SYMBOL_BELL,_("No notification channels"),
			_("Channels appear after an app sends a notification."));
		return;
	}
	for(size_t index=0;index<policy->count;index++){
		const notification_channel*channel=&policy->channels[index];
		lv_obj_t*item;
		snprintf(headline,sizeof(headline),"%s / %s",
			settings_notification_app(channel),settings_notification_category(channel));
		snprintf(supporting,sizeof(supporting),"%s: %s  %s: %s",
			_("Importance"),settings_importance_label(channel->importance),
			_("Bypass DND"),channel->bypass_dnd?_("Yes"):_("No"));
		item=aux_m3_list_item(list,NULL,headline,supporting);
		(void)aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,settings_notification_channel_clicked,LV_EVENT_CLICKED,
			(void*)(uintptr_t)index);
	}
}

static void settings_page_notification_channel(lv_obj_t*root){
	settings_services*services=settings_services_state();
	notification_policy*policy=&services->notifications;
	notification_channel*channel;
	char headline[NOTIFICATION_APP_MAX+NOTIFICATION_CATEGORY_MAX+8];
	lv_obj_t*page;
	lv_obj_t*list;
	if(!services->notifications_present||
		settings_main.notification_channel>=policy->count){
		page=settings_page_begin(
			root,_("Notification channel"),SETTINGS_VIEW_NOTIFICATIONS
		);
		list=aux_m3_list(page);
		(void)settings_static_item(list,LV_SYMBOL_BELL,_("Notification channel unavailable"),
			_("It may have disappeared when the notification service changed."));
		return;
	}
	channel=&policy->channels[settings_main.notification_channel];
	page=settings_page_begin(root,_("Notification channel"),SETTINGS_VIEW_NOTIFICATIONS);
	snprintf(headline,sizeof(headline),"%s / %s",
		settings_notification_app(channel),settings_notification_category(channel));
	list=aux_m3_list(page);
	(void)settings_static_item(list,NULL,headline,NULL);
	(void)aux_m3_section(page,_("Importance"));
	list=aux_m3_list(page);
	(void)settings_choice_with_cb(list,_("Low"),NOTIFICATION_IMPORTANCE_LOW,
		channel->importance==NOTIFICATION_IMPORTANCE_LOW,
		settings_notification_importance_clicked);
	(void)settings_choice_with_cb(list,_("Normal"),NOTIFICATION_IMPORTANCE_NORMAL,
		channel->importance==NOTIFICATION_IMPORTANCE_NORMAL,
		settings_notification_importance_clicked);
	(void)settings_choice_with_cb(list,_("High"),NOTIFICATION_IMPORTANCE_HIGH,
		channel->importance==NOTIFICATION_IMPORTANCE_HIGH,
		settings_notification_importance_clicked);
	(void)aux_m3_section(page,_("Do not disturb"));
	list=aux_m3_list(page);
	(void)settings_choice_with_cb(list,_("Allow during Do Not Disturb"),1,
		channel->bypass_dnd,settings_notification_bypass_clicked);
	(void)settings_choice_with_cb(list,_("Follow Do Not Disturb"),0,
		!channel->bypass_dnd,settings_notification_bypass_clicked);
}

static void usb_done(const char*operation,int result){
	if(result<0)settings_status_error(operation,errno);
	else settings_main.status[0]=0;
	settings_open(SETTINGS_VIEW_USB);
}

static void usb_chosen(void*opaque,int error,const gui_file_chooser_result*result){
	(void)opaque;
	settings_main.chooser=NULL;
	if(error==ECANCELED)return;
	if(!error&&result&&result->count==1){
		const gui_file_chooser_file*f=&result->files[0];
		int fd=settings_gadget_open(f->path,f->fd,settings_main.read_only);
		if(fd<0)error=errno;
		else{
			if(settings_main.image_fd>=0)close(settings_main.image_fd);
			settings_main.image_fd=fd;
			strlcpy(settings_main.image_path,f->path,sizeof(settings_main.image_path));
			close(f->fd);
			usb_done(_("Choose image"),0);
			return;
		}
	}
	if(result)for(size_t i=0;i<result->count;i++)close(result->files[i].fd);
	errno=error?:EPROTO;
	usb_done(_("Choose image"),-1);
}

static void usb_choose(lv_event_t*event){
	struct gui_file_chooser_options options={.mode=GUI_FILE_CHOOSER_OPEN,
		.title=settings_main.read_only?_("Choose disk image"):_("Choose writable disk image")};
	(void)event;
	if(settings_main.chooser)return;
	settings_main.chooser=gui_file_chooser_request(settings_main.usb.bus,&options,usb_chosen,NULL);
	if(!settings_main.chooser)usb_done(_("Choose image"),-1);
}

static void usb_option(lv_event_t*event){
	bool*option=lv_event_get_user_data(event);
	if(settings_main.chooser)return;
	*option=!*option;
	if(option==&settings_main.read_only&&settings_main.image_fd>=0&&
	   settings_gadget_image(settings_main.image_fd,*option)<0){
		close(settings_main.image_fd);settings_main.image_fd=-1;settings_main.image_path[0]=0;
	}
	settings_go(SETTINGS_VIEW_USB);
}

static void usb_add(lv_event_t*event){
	(void)event;
	int r=settings_gadget_add(&settings_main.usb,settings_main.image_fd,
		settings_main.read_only,settings_main.removable);
	if(!r){
		close(settings_main.image_fd);settings_main.image_fd=-1;settings_main.image_path[0]=0;
	}
	usb_done(_("Add image"),r);
}

static void usb_eject(lv_event_t*event){
	usb_done(_("Eject"),settings_gadget_lun(&settings_main.usb,true,(uintptr_t)lv_event_get_user_data(event)));
}

static void usb_remove(lv_event_t*event){
	usb_done(_("Remove"),settings_gadget_lun(&settings_main.usb,false,(uintptr_t)lv_event_get_user_data(event)));
}

static void usb_toggle(lv_event_t*event){
	settings_main.functions^=1U<<(uintptr_t)lv_event_get_user_data(event);
	settings_main.editing_functions=true;
	settings_go(SETTINGS_VIEW_USB);
}

static void usb_test(lv_event_t*event){
	char names[256]="";
	ipcbus_view functions=ipcbus_view_get(settings_gadget_property(&settings_main.usb,GADGET_LINK),"functions");
	(void)event;
	for(size_t i=0;i<ipcbus_view_count(functions)&&i<16;i++)if(settings_main.functions&(1U<<i)){
		const char*name=ipcbus_view_key_at(functions,i,NULL);
		if(!name||(names[0]&&strlcat(names,",",sizeof(names))>=sizeof(names))||
			strlcat(names,name,sizeof(names))>=sizeof(names)){
			errno=EOVERFLOW;usb_done(_("Test composition"),-1);return;
		}
	}
	int r=settings_gadget_test(&settings_main.usb,names[0]?names:"none");
	if(!r)settings_main.editing_functions=false;
	usb_done(_("Test composition"),r);
}

static void usb_confirm(lv_event_t*event){
	(void)event;
	usb_done(_("Keep composition"),settings_gadget_confirm(&settings_main.usb));
}

static bool usb_flag(ipcbus_view map,const char*key){
	bool value=false;
	ipcbus_view_bool(ipcbus_view_get(map,key),&value);
	return value;
}

static void usb_choice(lv_obj_t*list,const char*name,const char*state,bool selected,lv_event_cb_t cb,void*arg){
	lv_obj_t*item=aux_m3_list_item(list,NULL,name,state);
	aux_m3_list_item_set_selected(item,selected);
	if(selected)(void)aux_m3_text(aux_m3_list_item_trailing(item),AUX_M3_TEXT_BODY,LV_SYMBOL_OK);
	lv_obj_add_event_cb(item,cb,LV_EVENT_CLICKED,arg);
}

static const char*usb_state_label(const char*state){
	if(!strcmp(state,"selected"))return _("Selected");
	if(!strcmp(state,"configured"))return _("Configured");
	if(!strcmp(state,"disabled"))return _("Disabled");
	if(!strcmp(state,"suspended"))return _("Suspended");
	return state;
}

/* usbd lists the images to administrators only; everyone else gets a status page. */
static void settings_page_usb(lv_obj_t*root){
	settings_gadget*g=&settings_main.usb;
	lv_obj_t*page=settings_page_begin(root,_("USB Gadget"),SETTINGS_VIEW_HOME);
	lv_obj_t*list=aux_m3_list(page);
	settings_gadget_refresh(g);
	ipcbus_view link=settings_gadget_property(g,GADGET_LINK),sw=settings_gadget_property(g,GADGET_SWITCH);
	ipcbus_view functions=ipcbus_view_get(link,"functions"),luns=settings_gadget_property(g,GADGET_LUNS);
	const char*composition=ipcbus_view_string(settings_gadget_property(g,GADGET_COMPOSITION),NULL);
	const char*speed=ipcbus_view_string(ipcbus_view_get(link,"speed"),NULL);
	bool busy=usb_flag(sw,"testing")||usb_flag(sw,"pending");
	bool managed=ipcbus_view_type(luns)==IPCBUS_TYPE_ARRAY;
	int64_t error=0;
	settings_main.confirming=busy?settings_gadget_can_confirm(g):managed&&settings_main.editing_functions;
	settings_static_item(list,NULL,_("Composition"),composition?:_("Unavailable"));
	settings_static_item(list,NULL,_("Connection speed"),speed&&strcmp(speed,"unknown")?speed:_("Unknown"));
	if(ipcbus_view_int(ipcbus_view_get(sw,"error"),&error)&&error)
		settings_static_item(list,LV_SYMBOL_WARNING,_("Last composition change"),strerror(error));
	if(busy){
		const char*hint=_("Reconnect and confirm within 30 seconds. Otherwise the previous composition is restored.");
		if(settings_gadget_can_confirm(g))
			settings_action_item(list,NULL,_("Testing composition"),hint,_("Keep composition"),usb_confirm,NULL);
		else settings_static_item(list,NULL,_("Composition change in progress"),NULL);
	}
	(void)aux_m3_section(page,_("USB functions"));
	list=aux_m3_list(page);
	if(!settings_main.editing_functions)settings_main.functions=0;
	for(size_t i=0;i<ipcbus_view_count(functions)&&i<16;i++){
		const char*name=ipcbus_view_key_at(functions,i,NULL);
		const char*state=ipcbus_view_string(ipcbus_view_at(functions,i),NULL);
		if(!state||!name)continue;
		if(!settings_main.editing_functions&&strcmp(state,"disabled"))settings_main.functions|=1U<<i;
		if(managed&&!busy)usb_choice(list,name,usb_state_label(state),settings_main.functions&(1U<<i),
			usb_toggle,(void*)(uintptr_t)i);
		else settings_static_item(list,NULL,name,usb_state_label(state));
	}
	if(managed&&!busy&&settings_main.editing_functions)
		settings_action_item(list,NULL,_("Try selected functions"),_("Reverts in 30 seconds unless confirmed."),
			_("Test composition"),usb_test,NULL);
	(void)aux_m3_section(page,_("Mass storage"));
	list=aux_m3_list(page);
	if(!managed){
		settings_static_item(list,NULL,_("Only an administrator can manage USB functions and disk images."),NULL);
		return;
	}
	for(size_t i=0;i<ipcbus_view_count(luns);i++){
		ipcbus_view lun=ipcbus_view_at(luns,i);
		int64_t id;
		if(!ipcbus_view_int(ipcbus_view_get(lun,"lun"),&id)||id<0||id>=16)continue;
		bool ro=usb_flag(lun,"read_only"),removable=usb_flag(lun,"removable"),ejected=usb_flag(lun,"ejected");
		char title[96];
		snprintf(title,sizeof(title),"LUN %lld · %s · %s%s",(long long)id,ro?_("Read-only"):_("Writable"),
			removable?_("Removable"):_("Fixed"),ejected?_(" · Ejected"):"");
		const char*path=ipcbus_view_string(ipcbus_view_get(lun,"path"),NULL);
		void*arg=(void*)(uintptr_t)id;
		lv_obj_t*item=settings_action_item(list,NULL,title,path,_("Remove"),usb_remove,arg);
		if(removable&&!ejected){
			lv_obj_t*button=aux_m3_button(aux_m3_list_item_trailing(item),AUX_M3_BUTTON_TEXT,NULL,_("Eject"));
			lv_obj_add_event_cb(button,usb_eject,LV_EVENT_CLICKED,arg);
		}
	}
	usb_choice(list,_("Read-only"),NULL,settings_main.read_only,usb_option,&settings_main.read_only);
	usb_choice(list,_("Removable"),NULL,settings_main.removable,usb_option,&settings_main.removable);
	settings_action_item(list,NULL,_("Disk image"),settings_main.image_path,_("Choose image"),usb_choose,NULL);
	if(settings_main.image_fd>=0)settings_action_item(list,NULL,_("New LUN"),NULL,_("Add image"),usb_add,NULL);
}

static void(*const settings_pages[SETTINGS_VIEW_COUNT])(lv_obj_t*root)={
	[SETTINGS_VIEW_HOME]=settings_page_home,
	[SETTINGS_VIEW_THEME]=settings_page_theme,
	[SETTINGS_VIEW_WALLPAPER]=settings_page_wallpaper,
	[SETTINGS_VIEW_DISPLAY]=settings_page_display,
	[SETTINGS_VIEW_BACKLIGHT]=settings_page_backlight,
	[SETTINGS_VIEW_NAV]=settings_page_nav,
	[SETTINGS_VIEW_LANGUAGE]=settings_page_language,
	[SETTINGS_VIEW_DATETIME]=settings_page_datetime,
	[SETTINGS_VIEW_TIMEZONE]=settings_page_timezone,
	[SETTINGS_VIEW_LOCK]=settings_page_lock,
	[SETTINGS_VIEW_PIN]=settings_page_pin,
	[SETTINGS_VIEW_CUTOUT]=settings_page_cutout,
	[SETTINGS_VIEW_INPUT]=settings_page_input,
	[SETTINGS_VIEW_POINTER]=settings_page_pointer,
	[SETTINGS_VIEW_VIBRATION]=settings_page_vibration,
	[SETTINGS_VIEW_NETWORK]=settings_page_network,
	[SETTINGS_VIEW_BLUETOOTH]=settings_page_bluetooth,
	[SETTINGS_VIEW_USB]=settings_page_usb,
	[SETTINGS_VIEW_SYSTEM]=settings_page_system,
	[SETTINGS_VIEW_ABOUT]=settings_page_about,
	[SETTINGS_VIEW_WIFI]=settings_page_wifi,
	[SETTINGS_VIEW_WIFI_PASSWORD]=settings_page_wifi_password,
	[SETTINGS_VIEW_PERFORMANCE]=settings_page_performance,
	[SETTINGS_VIEW_GOVERNOR]=settings_page_governor,
	[SETTINGS_VIEW_LOGGING]=settings_page_logging,
	[SETTINGS_VIEW_LOG_LEVEL]=settings_page_log_level,
	[SETTINGS_VIEW_BOOT]=settings_page_boot,
	[SETTINGS_VIEW_FIRMWARE]=settings_page_firmware,
	[SETTINGS_VIEW_SECURITY]=settings_page_security,
	[SETTINGS_VIEW_STORAGE]=settings_page_storage,
	[SETTINGS_VIEW_NOTIFICATIONS]=settings_page_notifications,
	[SETTINGS_VIEW_NOTIFICATION_CHANNEL]=settings_page_notification_channel,
};

/* The text a control presents, so the same control can be found after a rebuild. */
static void settings_focus_text(lv_obj_t*obj,char*out,size_t size){
	size_t used=strlen(out);
	uint32_t count=lv_obj_get_child_count(obj);
	if(lv_obj_check_type(obj,&lv_textarea_class)&&lv_textarea_get_password_mode(obj))return;
	if(lv_obj_check_type(obj,&lv_label_class)){
		const char*text=lv_label_get_text(obj);
		size_t length=text?strlen(text):0;
		if(used&&used+1U<size)out[used++]=' ';
		if(length>=size-used)length=size-used-1U;
		if(length)memcpy(out+used,text,length),used+=length;
		out[used]=0;
	}
	for(uint32_t index=0;index<count;index++)
		settings_focus_text(lv_obj_get_child(obj,(int32_t)index),out,size);
}

static lv_obj_t*settings_focus_find(lv_group_t*group,const char*name){
	char text[sizeof(settings_main.focus_name)];
	if(!name[0])return NULL;
	for(uint32_t index=0;index<lv_group_get_obj_count(group);index++){
		lv_obj_t*obj=lv_group_get_obj_by_index(group,index);
		text[0]=0;
		settings_focus_text(obj,text,sizeof(text));
		if(!strcmp(text,name))return obj;
	}
	return NULL;
}

static void settings_save_focus(settings_view_id page){
	lv_group_t*group=lv_group_get_default();
	lv_obj_t*focused;
	if(page>=SETTINGS_VIEW_COUNT||!group||
		!(focused=lv_group_get_focused(group)))return;
	settings_main.saved_focus_name[page][0]=0;
	settings_focus_text(
		focused,settings_main.saved_focus_name[page],
		sizeof(settings_main.saved_focus_name[page])
	);
	settings_main.saved_focus_index[page]=-1;
	for(uint32_t index=0;index<lv_group_get_obj_count(group);index++)
		if(lv_group_get_obj_by_index(group,index)==focused){
			settings_main.saved_focus_index[page]=(int)index;
			break;
		}
	settings_main.saved_focus_valid[page]=true;
}

static void settings_focus_without_scroll(lv_obj_t*obj){
	bool scroll_on_focus=lv_obj_has_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	if(scroll_on_focus)lv_obj_remove_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_group_focus_obj(obj);
	if(scroll_on_focus)lv_obj_add_flag(obj,LV_OBJ_FLAG_SCROLL_ON_FOCUS);
}

/* Draws the current page into a cleaned screen; a redraw of the same page keeps its scroll. */
static void settings_draw(lv_obj_t*screen,int32_t scroll){
	lv_group_t*group=lv_group_get_default();
	lv_obj_t*first,*restore=NULL;
	bool page_changed=settings_main.shown!=settings_main.page;
	settings_bt_clear();
	settings_main.content=NULL;
	settings_main.clock_label=NULL;
	settings_main.password_input=NULL;
	settings_main.choose=NULL;
	/* Until here the old page's buttons were still up. */
	settings_main.confirming=false;
	settings_pages[settings_main.page](screen);
	settings_sync_secure();
	settings_main.shown=settings_main.page;
	settings_sync_ime();
	/* LVGL's keypad handler only moves focus once a control has it. */
	if(!group){
		explicit_bzero(settings_main.focus_name,sizeof(settings_main.focus_name));
		return;
	}
	if(settings_main.restore_focus){
		/* Bluetooth rows have a stable model key; text and list indexes do not. */
		if(settings_main.page==SETTINGS_VIEW_BLUETOOTH)
			restore=settings_bt_find_focus();
		else{
			restore=settings_focus_find(group,settings_main.focus_name);
			if(!restore&&settings_main.focus_index>=0)
				restore=lv_group_get_obj_by_index(group,(uint32_t)settings_main.focus_index);
		}
		settings_main.restore_focus=false;
	}
	if(!restore&&settings_main.page==SETTINGS_VIEW_BLUETOOTH)
		restore=settings_bt_find_focus();
	/* A removed Bluetooth action must not leave the keypad on a stale row. */
	if(!restore&&settings_main.page==SETTINGS_VIEW_BLUETOOTH)
		restore=settings_main.bt_back?:settings_main.bt_refresh;
	if(restore){
		settings_focus_without_scroll(restore);
		if(lv_obj_check_type(restore,&lv_textarea_class))
			lv_textarea_set_cursor_pos(restore,settings_main.focus_cursor);
		/* Only keys take the focus into a keyboard, and only key focus shows the chosen key. */
		else if(lv_obj_check_type(restore,&lv_keyboard_class))lv_obj_add_state(restore,LV_STATE_FOCUS_KEY);
	/* The passphrase page has focused its own field. */
	}else if((page_changed&&!settings_main.password_input)||!lv_group_get_focused(group)){
		if(page_changed&&settings_main.saved_focus_valid[settings_main.page]){
			restore=settings_focus_find(
				group,settings_main.saved_focus_name[settings_main.page]
			);
			if(!restore&&settings_main.saved_focus_index[settings_main.page]>=0)
				restore=lv_group_get_obj_by_index(
					group,(uint32_t)settings_main.saved_focus_index[settings_main.page]
				);
			if(restore)settings_focus_without_scroll(restore);
		}
		if(!restore){
			first=lv_group_get_obj_by_index(group,0);
			if(first)settings_focus_without_scroll(first);
		}
	}
	if(settings_main.content&&scroll>0){
		lv_obj_update_layout(screen);
		lv_obj_scroll_to_y(settings_main.content,scroll,LV_ANIM_OFF);
	}
	explicit_bzero(settings_main.focus_name,sizeof(settings_main.focus_name));
}

static void settings_render_async(void*unused){
	int32_t scroll=0;
	lv_group_t*group=lv_group_get_default();
	lv_obj_t*focused;
	(void)unused;
	/* Out of sight it stays pending; the event that shows the window asks again. */
	if(settings_main.activity_hidden)return;
	settings_main.render_pending=false;
	if(!settings_main.screen)return;
	if(settings_main.content&&settings_main.shown==settings_main.page)
		scroll=lv_obj_get_scroll_y(settings_main.content);
	else if(settings_main.page<SETTINGS_VIEW_COUNT)
		scroll=settings_main.scroll[settings_main.page];
	settings_main.restore_focus=false;
	settings_main.focus_name[0]=0;
	settings_main.focus_index=-1;
	settings_main.focus_cursor=0;
	focused=group?lv_group_get_focused(group):NULL;
	if(focused&&settings_main.shown==settings_main.page){
		settings_focus_text(focused,settings_main.focus_name,
			sizeof(settings_main.focus_name));
		for(uint32_t index=0;index<lv_group_get_obj_count(group);index++)
			if(lv_group_get_obj_by_index(group,index)==focused){
				settings_main.focus_index=(int)index;
				break;
			}
		if(lv_obj_check_type(focused,&lv_textarea_class))
			settings_main.focus_cursor=lv_textarea_get_cursor_pos(focused);
		settings_main.restore_focus=true;
	}
	/* The field's delete event must not clear what the rebuilt field restores. */
	settings_main.password_input=NULL;
	settings_bt_remember();
	lv_obj_clean(settings_main.screen);
	settings_draw(settings_main.screen,scroll);
}

void settings_build(lv_obj_t*screen,void*opaque){
	shell_prefs fresh;
	(void)opaque;
	if(!settings_main.window)settings_main.window=
		aux_lv_window_for_display(lv_obj_get_display(screen));
	if(settings_main.window&&settings_main.focused)
		aux_lv_window_become_default(settings_main.window);
	shell_prefs_init(&fresh);
	if (shell_prefs_load(&fresh, NULL) == 0) {
		settings_main.prefs.theme = fresh.theme;
		snprintf(settings_main.prefs.theme_pack,
			 sizeof(settings_main.prefs.theme_pack), "%s",
			 fresh.theme_pack);
	}
	settings_main.screen=screen;
	settings_sync_secure();
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	if(settings_main.window)
		(void)aux_lv_window_set_poll_observer(settings_main.window,settings_window_turn,NULL);
	settings_watch_page();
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

int settings_event(const struct window_event*event,void*opaque){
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
	/* These come with every frame and say nothing of where the window is. */
	case WINDOW_EVENT_FRAME:case WINDOW_EVENT_FRAME_OPPORTUNITY:
	case WINDOW_EVENT_COMMIT_DONE:break;
	default:
		settings_main.vibration_window_changed=true;
		break;
	}
	switch(event->type){
	case WINDOW_EVENT_ACTIVITY:
		settings_main.activity_paused=event->activity.state!=WINDOW_ACTIVITY_RESUMED;
		settings_main.activity_hidden=!window_activity_draws(event->activity.state);
		if(settings_main.render_pending&&!settings_main.activity_hidden){
			/* The first one may have passed out of sight, or may still be queued. */
			(void)lv_async_call_cancel(settings_render_async,NULL);
			lv_async_call(settings_render_async,NULL);
		}
		if(settings_main.screen)settings_watch_page();
		if(event->activity.state!=WINDOW_ACTIVITY_RESUMED){
			/* What covers the window may leave it the focus, and no focus loss stops the page. */
			if(settings_main.page==SETTINGS_VIEW_VIBRATION){
				__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
				settings_main.vibration_page_foreground=false;
				settings_vibration_stop_page();
				settings_vibration_reopen();
			}
			return AUX_LV_APP_EVENT_NONE;
		}
		/*
		 * A window that got the focus before it resumed was not told of it, and
		 * one that kept the focus while covered has its page to start again.
		 */
		if((settings_main.focused&&(settings_main.page!=SETTINGS_VIEW_VIBRATION||
			settings_main.vibration_page_foreground))||
			!settings_window_foreground())return AUX_LV_APP_EVENT_NONE;
		__attribute__((fallthrough));
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		settings_main.focused=true;
		if(settings_main.window)
			aux_lv_window_become_default(settings_main.window);
		settings_watch_page();
		settings_main.vibration_page_foreground=
			settings_main.page==SETTINGS_VIEW_VIBRATION&&
			settings_vibration_foreground();
		if(settings_main.page==SETTINGS_VIEW_VIBRATION){
			(void)settings_vibration_start_page();
			settings_open(SETTINGS_VIEW_VIBRATION);
		}
		if(settings_main.screen&&!settings_main.render_pending){
			settings_main.render_pending=true;
			lv_async_call(settings_render_async,NULL);
		}
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		settings_main.focused=false;
		settings_watch_page();
		__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
		settings_main.vibration_page_foreground=false;
		settings_vibration_stop_page();
		if(settings_main.page==SETTINGS_VIEW_VIBRATION)
			settings_vibration_reopen();
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_KEYBOARD_RESET:
		settings_vibration_stop_page();
		if(settings_main.page==SETTINGS_VIEW_VIBRATION&&
		   settings_vibration_foreground())
			(void)settings_vibration_start_page();
		if(settings_main.page==SETTINGS_VIEW_VIBRATION)
			settings_vibration_reopen();
		settings_sync_ime();
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_DESTROYED:
		settings_main.focused=false;
		__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
		settings_main.vibration_page_foreground=false;
		settings_vibration_stop_page();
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

enum aux_lv_app_back_result settings_back_step(void*opaque){
	(void)opaque;
	if(settings_main.page==SETTINGS_VIEW_HOME)return AUX_LV_APP_BACK_UNHANDLED;
	settings_go_back();
	return AUX_LV_APP_BACK_HANDLED;
}

int settings_ui_init(const settings_ui_config*config){
	if(!config||!config->backend){errno=EINVAL;return -1;}
	__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
	memset(&settings_main,0,sizeof(settings_main));
	settings_main.bluetooth.bus=-1;
	settings_main.watch_fd=-1;
	settings_main.usb=(settings_gadget){.bus=-1,.subscription=-1};
	settings_main.image_fd=-1;settings_main.read_only=settings_main.removable=true;
	settings_main.preferences=config->preferences?config->preferences:&settings_preferences;
	settings_main.preferences_opaque=config->preferences_opaque;
	shell_prefs_init(&settings_main.prefs);
	settings_row_menu_init(&settings_main.menu);
	settings_main.window_id=WINDOW_UAPI_ID_AUTO;
	settings_main.window=NULL;
	settings_main.page=SETTINGS_VIEW_HOME;
	if(settings_preferences_wm_socket(
		config->output,config->socket_override,settings_main.socket_path,
		sizeof(settings_main.socket_path)
	)<0)return -1;
	if(settings_live_information_init(
		&settings_main.information,&settings_main.menu,config->backend,
		settings_reset_rows,NULL,settings_back,NULL
	)<0)return -1;
	settings_main.information.model.backend_opaque=config->backend_opaque;
	if(config->prefs)settings_main.prefs=*config->prefs;
	else if(shell_prefs_load(&settings_main.prefs,NULL)<0)
		settings_status_error("Load settings",errno);
	{
		gui_wallpaper_state wallpaper;
		int bus=gui_bus();
		if(bus>=0&&gui_wallpaper_read(bus,&wallpaper)==0)
			settings_main.prefs.wallpaper=wallpaper.image?
				SHELL_PREFS_WALLPAPER_AUTO:wallpaper.preset;
	}
	if(aux_theme_pack_list(
		settings_main.theme_packs,AUX_THEME_PACK_MAX,&settings_main.theme_pack_count
	)<0)settings_status_error("Load themes",errno);
	gui_i18n_init_from_prefs(&settings_main.prefs);
	settings_main.output=config->output;
	/* Apply the stored brightness; a missing panel is not an error at startup. */
	if(settings_backlight_apply_output(settings_main.output,settings_main.prefs.brightness)<0)
		(void)settings_backlight_apply(NULL,settings_main.prefs.brightness);
	if(gui_window_output_dpi(config->output,&settings_main.output_dpi)<0)settings_main.output_dpi=0;
	settings_services_init();
	settings_vibration_init();
	settings_vibration_set_foreground_check(settings_vibration_worker_foreground);
	settings_vibration_set_intensity_policy(
		settings_vibration_intensity_allowed,NULL
	);
	return 0;
}

void settings_ui_destroy(void){
	__atomic_store_n(&vibration_foreground_cached,false,__ATOMIC_RELEASE);
	settings_vibration_stop_page();
	settings_vibration_destroy();
	settings_vibration_set_foreground_check(NULL);
	settings_vibration_set_intensity_policy(NULL,NULL);
	settings_usb_clear();
	settings_bt_clear();settings_bluetooth_close(&settings_main.bluetooth);
	explicit_bzero(settings_main.bt_drafts,sizeof(settings_main.bt_drafts));
	if(settings_main.ime_visible){
		(void)gui_wm_client_ime_hide(settings_main.socket_path,settings_main.window_id);
		settings_main.ime_visible=false;
	}
	if(settings_main.clock_timer)lv_timer_delete(settings_main.clock_timer);
	settings_main.clock_timer=NULL;
	if(settings_main.service_timer)lv_timer_delete(settings_main.service_timer);
	settings_main.service_timer=NULL;
	if(settings_main.secret_timer)lv_timer_delete(settings_main.secret_timer);
	settings_main.secret_timer=NULL;
	if(settings_main.watch_fd>=0)close(settings_main.watch_fd);
	settings_main.watch_fd=-1;
	if(settings_main.render_pending)(void)lv_async_call_cancel(settings_render_async,NULL);
	settings_main.render_pending=false;
	settings_password_clear();
	explicit_bzero(settings_main.focus_name,sizeof(settings_main.focus_name));
	settings_main.screen=settings_main.content=settings_main.clock_label=NULL;
	settings_main.password_input=NULL;
	settings_pin_entry_cancel(&settings_main.pin);
	settings_cutout_entry_cancel(&settings_main.cutout);
	settings_row_menu_destroy(&settings_main.menu);
	settings_live_information_destroy(&settings_main.information);
	settings_services_destroy();
}

const shell_prefs*settings_ui_prefs(void){
	return &settings_main.prefs;
}
