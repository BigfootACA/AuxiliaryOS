/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"preferences.h"
#include"navigation.h"
#include<gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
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
#include<unistd.h>

typedef struct settings_ctx{
	shell_prefs prefs;
	lv_obj_t*screen;
	char socket_path[UNIX_PATH_MAX];
	char status[128];
	settings_pin_entry pin;
	settings_cutout_entry cutout;
	int32_t row_y;
	size_t focused_row;
	void(*focused_action)(void*user);
	void*focused_user;
	uint32_t window_id;
	unsigned output;
	bool focused;
	bool ime_visible;
}settings_ctx;

typedef struct settings_row{
	char text[96];
	int32_t y;
	void(*action)(void*user);
	void*user;
}settings_row;

static settings_ctx settings_main;
static settings_row settings_rows[16];
static size_t settings_row_count;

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

static void settings_dpi_dec(void*user){
	shell_prefs previous=settings_main.prefs;
	(void)user;
	settings_main.prefs.dpi=settings_preferences_step_dpi(
		settings_main.prefs.dpi,false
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
		settings_main.prefs.dpi,true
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
	settings_row_count=0;
	settings_main.row_y=12;
	settings_main.focused_row=SETTINGS_MENU_NO_SELECTION;
}

static void settings_add_button(
	lv_obj_t*parent,const char*label,void(*cb)(void*user),void*user
){
	settings_row*row;
	(void)parent;
	if(!label||settings_row_count>=sizeof(settings_rows)/sizeof(settings_rows[0]))
		return;
	row=&settings_rows[settings_row_count++];
	memset(row,0,sizeof(*row));
	snprintf(row->text,sizeof(row->text),"%s",label);
	row->y=settings_main.row_y;
	row->action=cb;
	row->user=user;
	if(cb&&cb==settings_main.focused_action&&user==settings_main.focused_user)
		settings_main.focused_row=settings_row_count-1U;
	settings_main.row_y+=32;
}

static void settings_focus_row(size_t index){
	if(index>=settings_row_count||!settings_rows[index].action)return;
	settings_main.focused_row=index;
	settings_main.focused_action=settings_rows[index].action;
	settings_main.focused_user=settings_rows[index].user;
}

static void settings_normalize_focus(void){
	bool selectable[sizeof(settings_rows)/sizeof(settings_rows[0])]={0};
	size_t index;
	if(settings_main.focused_row<settings_row_count&&
		settings_rows[settings_main.focused_row].action)return;
	for(index=0;index<settings_row_count;index++)
		selectable[index]=settings_rows[index].action!=NULL;
	index=settings_menu_edge(selectable,settings_row_count,false);
	if(index==SETTINGS_MENU_NO_SELECTION){
		settings_main.focused_row=index;
		settings_main.focused_action=NULL;
		settings_main.focused_user=NULL;
		return;
	}
	settings_focus_row(index);
}

static bool settings_move_focus(bool forward){
	bool selectable[sizeof(settings_rows)/sizeof(settings_rows[0])]={0};
	size_t index;
	for(index=0;index<settings_row_count;index++)
		selectable[index]=settings_rows[index].action!=NULL;
	index=settings_menu_move(
		selectable,settings_row_count,settings_main.focused_row,forward
	);
	if(index==SETTINGS_MENU_NO_SELECTION||index==settings_main.focused_row)return false;
	settings_focus_row(index);
	return true;
}

static bool settings_focus_edge(bool last){
	bool selectable[sizeof(settings_rows)/sizeof(settings_rows[0])]={0};
	size_t index;
	for(index=0;index<settings_row_count;index++)
		selectable[index]=settings_rows[index].action!=NULL;
	index=settings_menu_edge(selectable,settings_row_count,last);
	if(index==SETTINGS_MENU_NO_SELECTION||index==settings_main.focused_row)return false;
	settings_focus_row(index);
	return true;
}

static bool settings_activate_focus(void){
	void(*action)(void*user);
	void*user;
	settings_normalize_focus();
	if(settings_main.focused_row>=settings_row_count)return false;
	action=settings_rows[settings_main.focused_row].action;
	user=settings_rows[settings_main.focused_row].user;
	if(!action)return false;
	action(user);
	return true;
}

static void settings_blit_focus(
	uint32_t*fb,uint32_t width,uint32_t height,const settings_row*row
){
	uint32_t left=width>24U?12U:0U,right=width>24U?width-12U:width;
	uint32_t top,bottom;
	if(!fb||!width||!height||!row||row->y<0||(uint32_t)row->y>=height)return;
	top=(uint32_t)row->y>4U?(uint32_t)row->y-4U:0U;
	bottom=(uint32_t)row->y+26U;
	if(bottom>height)bottom=height;
	for(uint32_t y=top;y<bottom;y++)
		for(uint32_t x=left;x<right;x++)fb[(size_t)y*width+x]=0xFF344055U;
}

static void settings_blit(uint32_t*fb,uint32_t width,uint32_t height,void*opaque){
	size_t index,count;
	lv_color_t white=lv_color_hex(0xffffff);
	(void)opaque;
	if(!fb||!width||!height||width>2048U||height>2048U)return;
	(void)aux_lv_fonts_init();
	count=(size_t)width*(size_t)height;
	for(index=0;index<count;index++)fb[index]=0xFF1E2430U;
	settings_normalize_focus();
	for(index=0;index<settings_row_count;index++){
		if(index==settings_main.focused_row)
			settings_blit_focus(fb,width,height,&settings_rows[index]);
		aux_lv_blit_ttf_text(
			fb,width,height,20,settings_rows[index].y,
			aux_lv_font_normal(),settings_rows[index].text,white
		);
	}
}

static bool settings_click(int32_t x,int32_t y,void*opaque){
	size_t index;
	void(*action)(void*user);
	void*user;
	(void)opaque;
	for(index=0;index<settings_row_count;index++){
		if(x<16||x>=464)continue;
		if(y<settings_rows[index].y||y>=settings_rows[index].y+32)continue;
		action=settings_rows[index].action;
		user=settings_rows[index].user;
		if(!action)return false;
		settings_focus_row(index);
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
	snprintf(dpi_text,sizeof(dpi_text),"DPI %u (-)",(unsigned)settings_main.prefs.dpi);
	settings_add_button(NULL,dpi_text,settings_dpi_dec,NULL);
	snprintf(dpi_text,sizeof(dpi_text),"DPI %u (+)",(unsigned)settings_main.prefs.dpi);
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
	settings_main.row_y=4;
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
	settings_main.row_y=4;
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
	case KEY_HOME:case KEY_PAGEUP:
		return settings_focus_edge(false)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_END:case KEY_PAGEDOWN:
		return settings_focus_edge(true)?
			AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
	case KEY_ENTER:case KEY_KPENTER:case KEY_SPACE:
		if(value==1&&settings_activate_focus())return AUX_LV_APP_EVENT_REDRAW;
		return AUX_LV_APP_EVENT_NONE;
	case KEY_ESC:
		if(value!=1)return AUX_LV_APP_EVENT_NONE;
		if(settings_row_count&&settings_rows[0].action==settings_back){
			settings_back(NULL);
			return AUX_LV_APP_EVENT_REDRAW;
		}
		return AUX_LV_APP_EVENT_QUIT;
	default:return AUX_LV_APP_EVENT_NONE;
	}
}

static int settings_event(const struct window_event*event,void*opaque){
	unsigned digit;
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)settings_main.window_id=event->window_id;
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
	if(event->input.input_type!=EV_KEY||!event->input.input_value)
		return AUX_LV_APP_EVENT_NONE;
	if(!settings_main.focused)return AUX_LV_APP_EVENT_NONE;
	if(!settings_pin_entry_active(&settings_main.pin)&&
		!settings_cutout_entry_active(&settings_main.cutout))
		return settings_menu_key(event->input.input_code,event->input.input_value);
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
		(unsigned)settings_main.prefs.dpi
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
	settings_add_button(NULL,gui_i18n_tr("Lock"),settings_page_lock,NULL);
	settings_add_button(NULL,gui_i18n_tr("About"),settings_page_about,NULL);
}

static void settings_build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	settings_main.screen=screen;
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x1e2430),0);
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
		.width=480,.height=520,.x=80,.y=200,.title="Settings",
		.build=settings_build,
		.blit=settings_blit,
		.click=settings_click,
		.event=settings_event,
	};
	const char*socket_override=NULL;
	int opt,rc;
	shell_prefs_init(&settings_main.prefs);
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
	rc=aux_lv_app_run(&host);
	if(settings_main.ime_visible){
		(void)gui_wm_client_ime_hide(settings_main.socket_path);
		settings_main.ime_visible=false;
	}
	settings_pin_entry_cancel(&settings_main.pin);
	settings_cutout_entry_cancel(&settings_main.cutout);
	if(rc<0){fprintf(stderr,"settings: %s\n",strerror(errno));return 1;}
	return rc;
}
