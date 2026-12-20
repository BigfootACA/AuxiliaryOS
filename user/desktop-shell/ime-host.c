/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ime-host.h"
#include"controller-keyboard.h"
#include"keyboard-grid.h"
#include<gui/lvgl-material.h>
#include<gui/lvgl-fonts.h>
#include<gui/wm-client.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/types.h>
#include<task-role.h>
#include<unistd.h>

static void shell_ime_send_mods(shell_ime *ime, uint32_t keycode,
				bool shift, bool ctrl, bool alt)
{
	if (!ime || !ime->target_window || !keycode)
		return;
	if (ime->controller) {
		if (ctrl)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTCTRL, true);
		if (alt)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTALT, true);
		if (shift)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTSHIFT, true);
		(void)gui_wm_client_send_key(
			ime->wm_path, ime->target_window,
			ime->target_birth, keycode, true);
		(void)gui_wm_client_send_key(
			ime->wm_path, ime->target_window,
			ime->target_birth, keycode, false);
		if (shift)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTSHIFT, false);
		if (alt)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTALT, false);
		if (ctrl)
			(void)gui_wm_client_send_key(
				ime->wm_path, ime->target_window,
				ime->target_birth, KEY_LEFTCTRL, false);
		return;
	}
	if (ctrl)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTCTRL, true);
	if (alt)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTALT, true);
	if (shift)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTSHIFT, true);
	(void)gui_wm_client_inject_key(ime->wm_path, keycode, true);
	(void)gui_wm_client_inject_key(ime->wm_path, keycode, false);
	if (shift)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTSHIFT, false);
	if (alt)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTALT, false);
	if (ctrl)
		(void)gui_wm_client_inject_key(ime->wm_path, KEY_LEFTCTRL, false);
}

static void shell_ime_send(shell_ime *ime, uint32_t keycode, bool shift)
{
	shell_ime_send_mods(ime, keycode, shift, false, false);
}

bool shell_ime_window_role_allowed(void){
	/* The role the kernel checks on the window, whoever started the shell. */
	char unit[64];
	if(task_role(getpid())==TASK_ROLE_SERVICE&&
		!task_role_unit(getpid(),unit,sizeof(unit))){
		if(!strcmp(unit,"desktop-session"))return true;
#ifdef CONFIG_SELFTEST
		if(!strcmp(unit,"desktop-shell-input-session"))return true;
#endif
	}
	return false;
}

bool shell_ime_status_due(
	bool watching,uint32_t*pending,uint32_t watch,uint64_t retry_after,
	uint64_t now
){
	if(watching){
		if(pending&&(*pending&watch)){
			*pending&=~watch;
			return true;
		}
		return retry_after&&now>=retry_after;
	}
	return !retry_after||now>=retry_after;
}

uint64_t shell_ime_status_retry_after(uint64_t now){
	return now+SHELL_IME_STATUS_RETRY_MS;
}

int shell_ime_status_read(void*opaque,gui_wm_ime_status*status){
	return gui_wm_client_ime_status(opaque,status);
}

int shell_ime_status_fetch(
	bool watching,uint32_t*pending,uint32_t watch,uint64_t*retry_after,
	uint64_t now,shell_ime_status_read_fn read,void*opaque,
	gui_wm_ime_status*status
){
	if(!retry_after||!read||!status){errno=EINVAL;return -1;}
	if(!shell_ime_status_due(
		watching,pending,watch,*retry_after,now
	))return 0;
	if(read(opaque,status)<0){
		*retry_after=shell_ime_status_retry_after(now);
		return -1;
	}
	*retry_after=0;
	return 1;
}

static void shell_ime_send_raw(shell_ime*ime,uint32_t keycode,bool pressed){
	if(!ime||!ime->target_window||!keycode)return;
	if(ime->controller)(void)gui_wm_client_send_key(
		ime->wm_path,ime->target_window,ime->target_birth,keycode,pressed
	);
	else (void)gui_wm_client_inject_key(ime->wm_path,keycode,pressed);
}

static void shell_ime_cancel(shell_ime*ime){
	if(ime->window){
		(void)gui_wm_client_ime_request(ime->wm_path,false);
		(void)gui_wm_client_ime_hide(ime->wm_path,ime->target_window);
	}
	shell_ime_hide(ime);
}

static void shell_ime_controller_labels(shell_ime*ime){
	const desktop_shell_controller_profile*profile=ime->controller_profile;
	for(size_t index=0;profile&&index<profile->item_count;index++){
		const desktop_shell_controller_item*item=&profile->items[index];
		lv_obj_t*label=ime->keys[index]?lv_obj_get_child(ime->keys[index],0):NULL;
		if(!label)continue;
		const char*text=item->label;
		char upper[2];
		if(item->action==DESKTOP_SHELL_CONTROLLER_ITEM_KEY&&ime->symbols&&item->alternate)
			text=item->alternate;
		if(item->action==DESKTOP_SHELL_CONTROLLER_ITEM_SYMBOLS&&ime->symbols)
			text=item->alternate?item->alternate:item->label;
		if(item->action==DESKTOP_SHELL_CONTROLLER_ITEM_KEY&&ime->upper&&!ime->symbols){
			upper[0]=(char)toupper((unsigned char)text[0]);
			upper[1]=0;
			text=upper;
		}
		lv_label_set_text(label,text);
	}
}

static void shell_ime_controller_focus(shell_ime*ime,size_t selected){
	lv_obj_t*button;
	if(!ime->controller_profile||selected>=ime->controller_profile->item_count)return;
	if(ime->selected<DESKTOP_SHELL_CONTROLLER_MAX_ITEMS&&ime->keys[ime->selected])
		lv_obj_remove_state(
			ime->keys[ime->selected],LV_STATE_FOCUSED|LV_STATE_FOCUS_KEY
		);
	ime->selected=selected;
	if(ime->controller_session.visible)ime->controller_session.selected=selected;
	button=ime->keys[selected];
	if(button){
		lv_obj_add_state(button,LV_STATE_FOCUSED|LV_STATE_FOCUS_KEY);
		lv_obj_scroll_to_view_recursive(button,LV_ANIM_OFF);
	}
}

static bool shell_ime_controller_relayout(
	shell_ime*ime,uint32_t width,uint32_t height
){
	const desktop_shell_controller_profile*profile;
	unsigned columns;
	if(!ime||!width||!height||!(profile=ime->controller_profile)||
		!desktop_shell_controller_profile_validate(profile))return false;
	columns=desktop_shell_controller_columns(profile,width,ime->dpi);
	if(!columns)return false;
	if(ime->selected>=profile->item_count)ime->selected=0;
	ime->width=width;
	ime->height=height;
	ime->columns=columns;
	ime->rows=(unsigned)((profile->item_count+columns-1U)/columns);
	if(ime->controller_session.visible)
		ime->controller_session.selected=ime->selected;
	return desktop_shell_controller_session_set_columns(
		&ime->controller_session,columns
	);
}

static bool shell_ime_controller_emit(
	void*opaque,const desktop_shell_controller_item*item,size_t index
){
	shell_ime*ime=opaque;
	uint32_t code;
	bool shift;
	(void)index;
	if(!ime||!ime->visible)return false;
	if(!item){
		shell_ime_send(ime,KEY_BACKSPACE,false);
		return true;
	}
	switch(item->action){
	case DESKTOP_SHELL_CONTROLLER_ITEM_SHIFT:
		ime->upper=!ime->upper;
		shell_ime_controller_labels(ime);
		return true;
	case DESKTOP_SHELL_CONTROLLER_ITEM_SYMBOLS:
		ime->symbols=!ime->symbols;
		shell_ime_controller_labels(ime);
		return true;
	case DESKTOP_SHELL_CONTROLLER_ITEM_SPACE:code=KEY_SPACE;shift=false;break;
	case DESKTOP_SHELL_CONTROLLER_ITEM_LEFT:code=KEY_LEFT;shift=false;break;
	case DESKTOP_SHELL_CONTROLLER_ITEM_RIGHT:code=KEY_RIGHT;shift=false;break;
	case DESKTOP_SHELL_CONTROLLER_ITEM_DELETE:code=KEY_BACKSPACE;shift=false;break;
	case DESKTOP_SHELL_CONTROLLER_ITEM_ENTER:code=KEY_ENTER;shift=false;break;
	case DESKTOP_SHELL_CONTROLLER_ITEM_DONE:
		shell_ime_send(ime,KEY_ENTER,false);
		shell_ime_cancel(ime);
		return true;
	case DESKTOP_SHELL_CONTROLLER_ITEM_CANCEL:
		shell_ime_cancel(ime);
		return true;
	case DESKTOP_SHELL_CONTROLLER_ITEM_KEY:
		if(!desktop_shell_keyboard_key_for_label(
			ime->symbols&&item->alternate?item->alternate:item->label,&code,&shift
		))return false;
		if(ime->upper&&!ime->symbols)shift=true;
		break;
	default:return false;
	}
	shell_ime_send(ime,code,shift);
	return true;
}

static void shell_ime_controller_activate(lv_event_t*event){
	shell_ime*ime=lv_event_get_user_data(event);
	lv_obj_t*button=lv_event_get_current_target(event);
	size_t index=(size_t)(uintptr_t)lv_obj_get_user_data(button);
	if(!ime||!ime->visible||!ime->controller_profile||
		index>=ime->controller_profile->item_count)return;
	shell_ime_controller_focus(ime,index);
	ime->controller_session.selected=index;
	(void)desktop_shell_controller_session_event(
		&ime->controller_session,DESKTOP_SHELL_CONTROLLER_ACTIVATE,true,
		shell_ime_controller_emit,ime
	);
}

static int shell_ime_controller_build(shell_ime*ime,lv_obj_t*screen){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_set_style_pad_all(screen,6,0);
	lv_obj_set_style_pad_row(screen,4,0);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_add_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(screen,LV_DIR_VER);
	lv_obj_set_scrollbar_mode(screen,LV_SCROLLBAR_MODE_ACTIVE);
	const desktop_shell_controller_profile*profile=ime->controller_profile;
	if(!profile||!desktop_shell_controller_profile_validate(profile))return -1;
	if(!shell_ime_controller_relayout(ime,ime->width,ime->height))return -1;
	for(size_t index=0;index<DESKTOP_SHELL_CONTROLLER_MAX_ITEMS;index++)ime->keys[index]=NULL;
	{
		size_t selected=ime->selected;
		if(selected>=profile->item_count)selected=0;
		ime->selected=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
		for(size_t index=0;profile&&index<profile->item_count;){
			lv_obj_t*row=lv_obj_create(screen);
			if(!row)return -1;
			lv_obj_remove_style_all(row);
			lv_obj_set_width(row,LV_PCT(100));
			lv_obj_set_height(row,shell_prefs_scale(36,ime->dpi));
			lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
			lv_obj_set_style_pad_column(row,4,0);
			for(size_t col=0;col<ime->columns&&index<profile->item_count;col++,index++){
				lv_obj_t*button=lv_button_create(row);
				lv_obj_t*label=button?lv_label_create(button):NULL;
				if(!label)return -1;
				lv_obj_set_height(button,LV_PCT(100));
				lv_obj_set_flex_grow(button,1);
				lv_obj_set_style_pad_all(button,0,0);
				lv_obj_set_style_outline_width(button,3,LV_STATE_FOCUSED);
				lv_obj_set_style_outline_pad(button,-3,LV_STATE_FOCUSED);
				lv_obj_set_style_outline_color(button,scheme->on_primary,LV_STATE_FOCUSED);
				lv_obj_set_style_bg_color(button,scheme->primary,LV_STATE_FOCUSED);
				lv_obj_set_style_text_color(button,scheme->on_primary,LV_STATE_FOCUSED);
				lv_obj_set_user_data(button,(void*)(uintptr_t)index);
				lv_obj_set_width(label,LV_PCT(100));
				lv_label_set_long_mode(label,LV_LABEL_LONG_CLIP);
				lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
				lv_obj_set_style_text_font(label,aux_lv_font_small(),0);
				lv_obj_align(label,LV_ALIGN_CENTER,0,0);
				lv_obj_add_event_cb(button,shell_ime_controller_activate,LV_EVENT_CLICKED,ime);
				ime->keys[index]=button;
			}
		}
		shell_ime_controller_labels(ime);
		shell_ime_controller_focus(ime,selected);
		if(ime->controller_session.visible)ime->controller_session.selected=selected;
	}
	return 0;
}

static void shell_ime_controller_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	shell_ime*ime=opaque;
	desktop_shell_controller_action action;
	bool pressed;
	(void)window;
	if(!ime||!ime->controller||!event)return;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		desktop_shell_controller_session_neutralize(&ime->controller_session);
		if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT&&ime->visible)
			shell_ime_cancel(ime);
		return;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY||event->input.input_code>KEY_MAX)return;
	pressed=event->input.input_value!=0;
	if(!ime->visible||!ime->controller_session.visible){
		if(!pressed)ime->consumed[event->input.input_code]=0;
		return;
	}
	if(desktop_shell_controller_action_for_profile_key(
		ime->controller_profile,event->input.input_code,&action
	)){
		if(pressed)ime->consumed[event->input.input_code]=1;
		bool handled=desktop_shell_controller_session_key_event(
			&ime->controller_session,event->input.input_code,pressed,
			shell_ime_controller_emit,ime
		);
		if(pressed&&handled&&action>=DESKTOP_SHELL_CONTROLLER_UP&&
			action<=DESKTOP_SHELL_CONTROLLER_RIGHT)
			shell_ime_controller_focus(ime,ime->controller_session.selected);
		if(!pressed)ime->consumed[event->input.input_code]=0;
		if(pressed&&action==DESKTOP_SHELL_CONTROLLER_CANCEL)shell_ime_cancel(ime);
		return;
	}
	if(ime->consumed[event->input.input_code]){
		if(!pressed)ime->consumed[event->input.input_code]=0;
		return;
	}
	/* A physical keyboard keeps typing into the field while the pad surface is focused. */
	if(event->input.source_kind==WINDOW_INPUT_SOURCE_KEYBOARD&&ime->target_window)
		shell_ime_send_raw(ime,event->input.input_code,pressed);
}

static void shell_ime_scheme(aux_m3_scheme *scheme, shell_prefs_theme *out_theme)
{
	shell_prefs prefs;

	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs, NULL);
	if (out_theme)
		*out_theme = prefs.theme;
	aux_m3_scheme_for(scheme, prefs.theme);
}

static void shell_ime_sync_mod_buttons(shell_ime *ime)
{
	aux_m3_scheme scheme;

	if (!ime)
		return;
	shell_ime_scheme(&scheme, NULL);
	if (ime->ctrl_btn) {
		lv_obj_set_style_bg_color(
			ime->ctrl_btn,
			ime->mod_ctrl ? scheme.primary : scheme.surface_container_highest, 0
		);
		lv_obj_set_style_text_color(
			ime->ctrl_btn,
			ime->mod_ctrl ? scheme.on_primary : scheme.on_surface, 0
		);
	}
	if (ime->alt_btn) {
		lv_obj_set_style_bg_color(
			ime->alt_btn,
			ime->mod_alt ? scheme.primary : scheme.surface_container_highest, 0
		);
		lv_obj_set_style_text_color(
			ime->alt_btn,
			ime->mod_alt ? scheme.on_primary : scheme.on_surface, 0
		);
	}
}

static void shell_ime_emit_with_sticky(shell_ime *ime, uint32_t keycode, bool shift)
{
	bool ctrl = ime->mod_ctrl;
	bool alt = ime->mod_alt;

	shell_ime_send_mods(ime, keycode, shift, ctrl, alt);
	if (ctrl || alt) {
		ime->mod_ctrl = false;
		ime->mod_alt = false;
		shell_ime_sync_mod_buttons(ime);
	}
}

struct shell_ime_extra_spec {
	const char *label;
	uint32_t keycode;
	bool shift;
};

static const struct shell_ime_extra_spec shell_ime_extra_keys[] = {
	{ "Esc", KEY_ESC, false },
	{ "Tab", KEY_TAB, false },
	{ "Ctrl", 0, false },
	{ "Alt", 0, false },
	{ LV_SYMBOL_LEFT, KEY_LEFT, false },
	{ LV_SYMBOL_DOWN, KEY_DOWN, false },
	{ LV_SYMBOL_UP, KEY_UP, false },
	{ LV_SYMBOL_RIGHT, KEY_RIGHT, false },
	{ "/", KEY_SLASH, false },
	{ "-", KEY_MINUS, false },
	{ "|", KEY_BACKSLASH, true },
	{ "~", KEY_GRAVE, true },
	{ "_", KEY_MINUS, true },
	{ ":", KEY_SEMICOLON, true },
	{ "Home", KEY_HOME, false },
	{ "End", KEY_END, false },
	{ "PgUp", KEY_PAGEUP, false },
	{ "PgDn", KEY_PAGEDOWN, false },
};

static void shell_ime_extra_clicked(lv_event_t *event)
{
	shell_ime *ime = lv_event_get_user_data(event);
	lv_obj_t *btn = lv_event_get_current_target(event);
	uintptr_t idx = (uintptr_t)lv_obj_get_user_data(btn);

	if (!ime || !ime->visible)
		return;
	if (idx == (uintptr_t)-1) {
		shell_ime_cancel(ime);
		return;
	}
	if (idx >= sizeof(shell_ime_extra_keys) / sizeof(shell_ime_extra_keys[0]))
		return;
	if (btn == ime->ctrl_btn) {
		ime->mod_ctrl = !ime->mod_ctrl;
		shell_ime_sync_mod_buttons(ime);
		return;
	}
	if (btn == ime->alt_btn) {
		ime->mod_alt = !ime->mod_alt;
		shell_ime_sync_mod_buttons(ime);
		return;
	}
	shell_ime_emit_with_sticky(ime, shell_ime_extra_keys[idx].keycode,
				   shell_ime_extra_keys[idx].shift);
}

static void shell_ime_keyboard_event(lv_event_t *event)
{
	shell_ime *ime = lv_event_get_user_data(event);
	uint32_t keycode;
	bool shift;
	uint16_t button;
	const char *text;
	lv_obj_t *keyboard;

	if (!ime || !ime->visible)
		return;
	keyboard = lv_event_get_target(event);
	button = lv_keyboard_get_selected_btn(keyboard);
	text = lv_keyboard_get_button_text(keyboard, button);
	if (!text || !text[0])
		return;
	if (!strcmp(text, "ABC")) {
		lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_TEXT_UPPER);
		return;
	}
	if (!strcmp(text, "abc")) {
		lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
		return;
	}
	if (!strcmp(text, "1#")) {
		lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_SPECIAL);
		return;
	}
	if (!strcmp(text, LV_SYMBOL_KEYBOARD) || !strcmp(text, LV_SYMBOL_CLOSE)) {
		shell_ime_cancel(ime);
		return;
	}
	if (!strcmp(text, LV_SYMBOL_OK)) {
		shell_ime_emit_with_sticky(ime, KEY_ENTER, false);
		return;
	}
	if (!strcmp(text, LV_SYMBOL_BACKSPACE) || !strcmp(text, "Backspace"))
		shell_ime_emit_with_sticky(ime, KEY_BACKSPACE, false);
	else if (!strcmp(text, LV_SYMBOL_NEW_LINE) || !strcmp(text, "Enter") ||
		 text[0] == '\n')
		shell_ime_emit_with_sticky(ime, KEY_ENTER, false);
	else if (!strcmp(text, LV_SYMBOL_LEFT))
		shell_ime_emit_with_sticky(ime, KEY_LEFT, false);
	else if (!strcmp(text, LV_SYMBOL_RIGHT))
		shell_ime_emit_with_sticky(ime, KEY_RIGHT, false);
	else if (desktop_shell_keyboard_key_for_label(text, &keycode, &shift))
		shell_ime_emit_with_sticky(ime, keycode, shift);
}

static void shell_ime_layout(shell_ime *ime)
{
	lv_obj_t *screen = (lv_obj_t *)aux_lv_window_screen(ime->window);
	int32_t bar_h = 0;
	int32_t kb_h;

	if (!screen || !ime->keyboard)
		return;
	if (ime->show_extra_bar && ime->extra_bar) {
		bar_h = (int32_t)shell_prefs_scale(38U, ime->dpi);
		if (bar_h > (int32_t)ime->height / 4)
			bar_h = (int32_t)ime->height / 4;
		lv_obj_clear_flag(ime->extra_bar, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_size(ime->extra_bar, LV_PCT(100), bar_h);
		lv_obj_align(ime->extra_bar, LV_ALIGN_TOP_MID, 0, 0);
	} else if (ime->extra_bar) {
		lv_obj_add_flag(ime->extra_bar, LV_OBJ_FLAG_HIDDEN);
	}
	kb_h = (int32_t)ime->height - bar_h;
	if (kb_h < 0)
		kb_h = 0;
	lv_obj_set_size(ime->keyboard, LV_PCT(100), kb_h);
	lv_obj_align(ime->keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_invalidate(screen);
}

static int shell_ime_build_controls(shell_ime *ime)
{
	lv_obj_t *screen = (lv_obj_t *)aux_lv_window_screen(ime->window);
	aux_m3_scheme scheme;
	shell_prefs_theme theme = SHELL_PREFS_THEME_DARK;
	int32_t pad = (int32_t)shell_prefs_scale(3U, ime->dpi);
	lv_obj_t *scroll_row, *hide_btn, *hide_lbl;

	if (!screen) {
		errno = EINVAL;
		return -1;
	}
	shell_ime_scheme(&scheme, &theme);
	ime->theme = theme;
	ime->theme_set = true;
	lv_obj_set_style_bg_color(screen, scheme.surface_container, 0);
	lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
	ime->textarea = NULL;
	ime->ctrl_btn = NULL;
	ime->alt_btn = NULL;
	ime->mod_ctrl = false;
	ime->mod_alt = false;

	ime->extra_bar = lv_obj_create(screen);
	if (!ime->extra_bar) {
		errno = ENOMEM;
		return -1;
	}
	lv_obj_remove_style_all(ime->extra_bar);
	lv_obj_set_style_bg_color(ime->extra_bar, scheme.surface_container_low, 0);
	lv_obj_set_style_bg_opa(ime->extra_bar, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(ime->extra_bar, scheme.outline_variant, 0);
	lv_obj_set_style_border_width(ime->extra_bar, 1, 0);
	lv_obj_set_style_border_side(ime->extra_bar,
				     LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_pad_hor(ime->extra_bar, pad, 0);
	lv_obj_set_style_pad_ver(ime->extra_bar, pad, 0);
	lv_obj_set_style_pad_column(ime->extra_bar, pad, 0);
	lv_obj_set_flex_flow(ime->extra_bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ime->extra_bar, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(ime->extra_bar, LV_OBJ_FLAG_SCROLLABLE);

	scroll_row = lv_obj_create(ime->extra_bar);
	lv_obj_remove_style_all(scroll_row);
	lv_obj_set_height(scroll_row, LV_PCT(100));
	lv_obj_set_flex_grow(scroll_row, 1);
	lv_obj_set_flex_flow(scroll_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(scroll_row, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(scroll_row, pad, 0);
	lv_obj_set_scroll_dir(scroll_row, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(scroll_row, LV_SCROLLBAR_MODE_OFF);

	for (size_t i = 0; i < sizeof(shell_ime_extra_keys) / sizeof(shell_ime_extra_keys[0]); i++) {
		lv_obj_t *btn = lv_button_create(scroll_row);
		lv_obj_t *lbl = btn ? lv_label_create(btn) : NULL;

		if (!lbl) {
			errno = ENOMEM;
			return -1;
		}
		lv_obj_set_height(btn, LV_PCT(100));
		lv_obj_set_width(btn, LV_SIZE_CONTENT);
		lv_obj_set_style_min_width(btn, (int32_t)shell_prefs_scale(40U, ime->dpi), 0);
		lv_obj_set_style_pad_hor(btn, (int32_t)shell_prefs_scale(9U, ime->dpi), 0);
		lv_obj_set_style_pad_ver(btn, 0, 0);
		lv_obj_set_style_radius(btn, (int32_t)shell_prefs_scale(6U, ime->dpi), 0);
		lv_obj_set_style_bg_color(btn, scheme.surface_container_highest, 0);
		lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		lv_obj_set_style_text_color(btn, scheme.on_surface, 0);
		lv_obj_set_style_text_font(btn, aux_lv_font_px(13), 0);
		lv_label_set_text(lbl, shell_ime_extra_keys[i].label);
		lv_obj_center(lbl);
		lv_obj_set_user_data(btn, (void *)(uintptr_t)i);
		lv_obj_add_event_cb(btn, shell_ime_extra_clicked, LV_EVENT_CLICKED, ime);
		if (!strcmp(shell_ime_extra_keys[i].label, "Ctrl"))
			ime->ctrl_btn = btn;
		else if (!strcmp(shell_ime_extra_keys[i].label, "Alt"))
			ime->alt_btn = btn;
	}

	hide_btn = lv_button_create(ime->extra_bar);
	hide_lbl = hide_btn ? lv_label_create(hide_btn) : NULL;
	if (!hide_lbl) {
		errno = ENOMEM;
		return -1;
	}
	lv_obj_set_size(hide_btn, (int32_t)shell_prefs_scale(40U, ime->dpi), LV_PCT(100));
	lv_obj_set_style_pad_all(hide_btn, 0, 0);
	lv_obj_set_style_radius(hide_btn, (int32_t)shell_prefs_scale(6U, ime->dpi), 0);
	lv_obj_set_style_bg_color(hide_btn, scheme.surface_container_high, 0);
	lv_obj_set_style_bg_opa(hide_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(hide_btn, 0, 0);
	lv_obj_set_style_shadow_width(hide_btn, 0, 0);
	lv_obj_set_style_text_color(hide_btn, scheme.on_surface_variant, 0);
	lv_label_set_text(hide_lbl, LV_SYMBOL_DOWN);
	lv_obj_center(hide_lbl);
	lv_obj_set_user_data(hide_btn, (void *)(uintptr_t)-1);
	lv_obj_add_event_cb(hide_btn, shell_ime_extra_clicked, LV_EVENT_CLICKED, ime);

	ime->keyboard = lv_keyboard_create(screen);
	if (!ime->keyboard) {
		errno = ENOMEM;
		return -1;
	}
	if (!lv_obj_remove_event_cb(ime->keyboard, lv_keyboard_def_event_cb)) {
		errno = EINVAL;
		return -1;
	}
	lv_obj_set_style_bg_color(ime->keyboard, scheme.surface_container, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(ime->keyboard, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_border_width(ime->keyboard, 0, LV_PART_MAIN);
	lv_obj_set_style_pad_all(ime->keyboard, pad, LV_PART_MAIN);
	lv_obj_set_style_pad_gap(ime->keyboard, pad, LV_PART_MAIN);
	lv_obj_set_style_bg_color(ime->keyboard,
				  scheme.dark ? scheme.surface_container_highest :
						lv_color_white(),
				  LV_PART_ITEMS);
	lv_obj_set_style_bg_opa(ime->keyboard, LV_OPA_COVER, LV_PART_ITEMS);
	lv_obj_set_style_text_color(ime->keyboard, scheme.on_surface, LV_PART_ITEMS);
	lv_obj_set_style_border_width(ime->keyboard, 0, LV_PART_ITEMS);
	lv_obj_set_style_shadow_width(ime->keyboard, 0, LV_PART_ITEMS);
	lv_obj_set_style_text_font(ime->keyboard, aux_lv_font_px(18), LV_PART_ITEMS);
	lv_obj_set_style_radius(ime->keyboard, (int32_t)shell_prefs_scale(6U, ime->dpi),
				LV_PART_ITEMS);
	lv_obj_set_style_bg_color(ime->keyboard, scheme.secondary_container,
				  LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_text_color(ime->keyboard, scheme.on_secondary_container,
				    LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(ime->keyboard, scheme.primary,
				  LV_PART_ITEMS | LV_STATE_PRESSED);
	lv_obj_set_style_text_color(ime->keyboard, scheme.on_primary,
				    LV_PART_ITEMS | LV_STATE_PRESSED);
	lv_obj_add_event_cb(
		ime->keyboard, shell_ime_keyboard_event, LV_EVENT_VALUE_CHANGED, ime
	);
	return 0;
}

int shell_ime_open(
	shell_ime*ime,unsigned output,uint32_t dpi,uint32_t width,uint32_t height,
	uint32_t y,const char*wm_path,bool controller
){
	struct aux_lv_window_create options;
	lv_obj_t*screen;
	if(!ime||!width||!height){errno=EINVAL;return -1;}
	memset(ime,0,sizeof(*ime));
	ime->controller=controller;
	ime->output=output;
	ime->dpi=dpi?dpi:SHELL_PREFS_DPI_DEFAULT;
	ime->width=width;
	ime->height=height;
	ime->y=y;
	ime->wm_path=wm_path?wm_path:WM_BUS_PATH;
	if(controller){
		ime->controller_profile=desktop_shell_controller_profile_default();
		desktop_shell_controller_session_init(
			&ime->controller_session,ime->controller_profile
		);
	}
	options=(struct aux_lv_window_create){
		.output=output,
		.x=0,
		.y=(int64_t)y,
		.width=width,
		.height=height,
		.dpi=ime->dpi,
		.role=shell_ime_window_role_allowed()?WINDOW_ROLE_IME:WINDOW_ROLE_NONE,
		.title="System IME",
		.disable_keypad=controller,
		.no_keyboard_focus=!controller,
		.start_hidden=true,
		.event_observer=controller?shell_ime_controller_event:NULL,
		.event_opaque=ime,
	};
	ime->window=aux_lv_window_create(&options);
	if(!ime->window)return -1;
	screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
	/* Opaque: on a desktop it lies over windows and the dock, not beside them. */
	{
		aux_m3_scheme scheme;

		shell_ime_scheme(&scheme, &ime->theme);
		ime->theme_set = true;
		lv_obj_set_style_bg_color(screen, scheme.surface_container, 0);
	}
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	if(controller){
		if(shell_ime_controller_build(ime,screen)<0){
			shell_ime_close(ime);
			return -1;
		}
		return 0;
	}
	if(shell_ime_build_controls(ime)<0){
		aux_lv_window_destroy(ime->window);
		memset(ime,0,sizeof(*ime));
		return -1;
	}
	(void)gui_window_client_set_visible(aux_lv_window_client(ime->window),false,2);
	(void)gui_window_client_restack(
		aux_lv_window_client(ime->window),WINDOW_RESTACK_LOWER,3
	);
	aux_lv_window_set_refresh(ime->window,false);
	ime->visible=false;
	shell_ime_layout(ime);
	if(ime->textarea)lv_anim_delete(ime->textarea,NULL);
	return 0;
}

void shell_ime_close(shell_ime*ime){
	if(!ime)return;
	if(ime->window)aux_lv_window_destroy(ime->window);
	memset(ime,0,sizeof(*ime));
}

void shell_ime_set_geometry(
	shell_ime*ime,uint32_t width,uint32_t height,uint32_t y
){
	bool changed,y_changed,dpi_changed;
	if(!ime||!ime->window)return;
	changed=ime->width!=width||ime->height!=height;
	y_changed=ime->y!=y;
	ime->width=width;
	ime->height=height;
	ime->y=y;
	dpi_changed=ime->dpi!=shell_prefs_ui_dpi();
	if(dpi_changed){
		ime->dpi=shell_prefs_ui_dpi();
		aux_lv_window_set_dpi(ime->window,ime->dpi);
	}
	if(changed||dpi_changed)ime->rendered=false;
	if((changed||dpi_changed)&&ime->controller){
		lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
		if(screen){
			lv_obj_clean(screen);
			(void)shell_ime_controller_build(ime,screen);
		}
	}
	if(y_changed)
		(void)gui_window_client_move(
			aux_lv_window_client(ime->window),0,(int64_t)y,10
		);
	if(changed)(void)aux_lv_window_resize(ime->window,width,height,11);
	if(dpi_changed&&!ime->controller){
		lv_obj_t*screen;
		screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
		if(!screen)return;
		lv_obj_clean(screen);
		ime->extra_bar = NULL;
		ime->ctrl_btn = NULL;
		ime->alt_btn = NULL;
		ime->textarea=NULL;
		ime->keyboard=NULL;
		if(shell_ime_build_controls(ime)<0)return;
	}
	if(!ime->controller)shell_ime_layout(ime);
}

void shell_ime_set_terminal(shell_ime *ime, bool terminal)
{
	if (!ime || ime->controller)
		return;
	if (ime->show_extra_bar == terminal)
		return;
	ime->show_extra_bar = terminal;
	ime->rendered = false;
	if (!ime->window)
		return;
	shell_ime_layout(ime);
	if (ime->visible) {
		lv_display_t *prev = lv_display_get_default();

		aux_lv_window_become_default(ime->window);
		aux_lv_tick(16);
		aux_lv_timer_handler();
		if (aux_lv_window_present(ime->window) == 0)
			ime->rendered = true;
		if (prev && prev != aux_lv_window_display(ime->window))
			lv_display_set_default(prev);
	}
}

void shell_ime_sync_theme(shell_ime *ime)
{
	aux_m3_scheme scheme;
	shell_prefs_theme theme = SHELL_PREFS_THEME_DARK;
	lv_obj_t *screen;

	if (!ime || !ime->window || ime->controller)
		return;
	shell_ime_scheme(&scheme, &theme);
	if (ime->theme_set && ime->theme == theme)
		return;
	screen = (lv_obj_t *)aux_lv_window_screen(ime->window);
	if (!screen)
		return;
	lv_obj_clean(screen);
	ime->extra_bar = NULL;
	ime->ctrl_btn = NULL;
	ime->alt_btn = NULL;
	ime->textarea = NULL;
	ime->keyboard = NULL;
	if (shell_ime_build_controls(ime) < 0)
		return;
	shell_ime_layout(ime);
	ime->rendered = false;
	if (ime->visible) {
		lv_display_t *prev = lv_display_get_default();

		aux_lv_window_become_default(ime->window);
		aux_lv_tick(16);
		aux_lv_timer_handler();
		if (aux_lv_window_present(ime->window) == 0)
			ime->rendered = true;
		if (prev && prev != aux_lv_window_display(ime->window))
			lv_display_set_default(prev);
	}
}

void shell_ime_prewarm(shell_ime*ime){
	lv_display_t*prev;
	if(!ime||!ime->window||ime->controller||ime->rendered||ime->visible)return;
	prev=lv_display_get_default();
	aux_lv_window_set_refresh(ime->window,true);
	aux_lv_window_become_default(ime->window);
	aux_lv_tick(16);
	aux_lv_timer_handler();
	if(aux_lv_window_present(ime->window)==0)ime->rendered=true;
	aux_lv_window_set_refresh(ime->window,false);
	if(prev)lv_display_set_default(prev);
}

void shell_ime_show(shell_ime*ime,uint32_t target_window,uint64_t birth){
	bool need_present;
	if(!ime||!ime->window)return;
	shell_ime_sync_theme(ime);
	if(ime->visible&&ime->target_window==target_window&&ime->target_birth==birth)return;
	if(ime->visible&&ime->target_window!=target_window)
		desktop_shell_controller_session_neutralize(&ime->controller_session);
	if(ime->controller&&!desktop_shell_controller_session_show(
		&ime->controller_session,target_window
	))return;
	if(ime->controller){
		ime->upper=false;
		ime->symbols=false;
		shell_ime_controller_labels(ime);
		shell_ime_controller_focus(ime,0);
	}
	ime->visible=true;
	ime->target_window=target_window;
	ime->target_birth=birth;
	need_present=!ime->rendered||ime->controller;
	if(target_window&&!ime->controller)
		(void)gui_wm_client_activate(ime->wm_path,target_window,birth);
	(void)gui_window_client_restack(aux_lv_window_client(ime->window),
					WINDOW_RESTACK_RAISE, 13);
	(void)gui_window_client_set_visible(aux_lv_window_client(ime->window),
					    true, 12);
	aux_lv_window_set_refresh(ime->window,true);
	if (need_present) {
		lv_display_t *prev = lv_display_get_default();

		aux_lv_window_become_default(ime->window);
		aux_lv_tick(16);
		aux_lv_timer_handler();
		if (aux_lv_window_present(ime->window) == 0)
			ime->rendered = true;
		if (prev && prev != aux_lv_window_display(ime->window))
			lv_display_set_default(prev);
	}
	if(ime->controller)(void)gui_wm_client_activate(
		ime->wm_path,aux_lv_window_id(ime->window),0
	);
}

void shell_ime_hide(shell_ime*ime){
	if(!ime||!ime->visible)return;
	if(ime->controller){
		desktop_shell_controller_session_neutralize(&ime->controller_session);
		desktop_shell_controller_session_hide(&ime->controller_session);
	}
	ime->visible=false;
	ime->target_window=0;
	ime->target_birth=0;
	ime->mod_ctrl = false;
	ime->mod_alt = false;
	shell_ime_sync_mod_buttons(ime);
	if(ime->textarea)lv_anim_delete(ime->textarea,NULL);
	if(!ime->window)return;
	(void)gui_window_client_set_visible(aux_lv_window_client(ime->window),false,14);
	aux_lv_window_set_refresh(ime->window,false);
}

int shell_ime_poll(shell_ime*ime,int timeout_ms){
	if(!ime||!ime->window||!ime->visible)return 0;
	return aux_lv_window_poll(ime->window,timeout_ms);
}

void shell_ime_controller_test_event(
	shell_ime*ime,uint16_t code,int32_t value,uint32_t source_kind
){
	struct window_event event={
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={
			.source_kind=source_kind,
			.input_type=EV_KEY,
			.input_code=code,
			.input_value=value,
		},
	};
	shell_ime_controller_event(ime,NULL,&event);
}

void shell_ime_controller_test_focus_lost(shell_ime*ime){
	struct window_event event={.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT};
	shell_ime_controller_event(ime,NULL,&event);
}

bool shell_ime_controller_test_show(shell_ime*ime,uint32_t target){
	if(!ime||!ime->controller_profile||!target)return false;
	ime->visible=true;
	ime->target_window=target;
	return desktop_shell_controller_session_show(&ime->controller_session,target);
}

bool shell_ime_controller_test_select(shell_ime*ime,size_t index){
	if(!ime||!ime->controller_profile||index>=ime->controller_profile->item_count||
		!ime->visible)return false;
	shell_ime_controller_focus(ime,index);
	ime->controller_session.selected=index;
	return true;
}

bool shell_ime_controller_test_geometry(
	shell_ime*ime,uint32_t width,uint32_t height
){
	if(!shell_ime_controller_relayout(ime,width,height))return false;
	if(ime->test_screen){
		lv_obj_clean(ime->test_screen);
		if(shell_ime_controller_build(ime,ime->test_screen)<0)return false;
		lv_obj_update_layout(ime->test_screen);
	}
	return true;
}

bool shell_ime_controller_test_build(
	shell_ime*ime,uint32_t width,uint32_t height
){
	if(!ime||!ime->controller||!ime->controller_profile||!width||!height)return false;
	if(ime->test_display)lv_display_delete(ime->test_display);
	free(ime->test_buffer);
	ime->test_display=lv_display_create((int32_t)width,(int32_t)height);
	if(!ime->test_display)return false;
	ime->test_buffer=calloc((size_t)width*height,4U);
	if(!ime->test_buffer){
		lv_display_delete(ime->test_display);
		ime->test_display=NULL;
		return false;
	}
	lv_display_set_buffers(
		ime->test_display,ime->test_buffer,NULL,
		(uint32_t)((size_t)width*height*4U),LV_DISPLAY_RENDER_MODE_DIRECT
	);
	lv_display_set_default(ime->test_display);
	ime->width=width;
	ime->height=height;
	ime->test_screen=lv_display_get_screen_active(ime->test_display);
	if(!ime->test_screen){
		lv_display_delete(ime->test_display);
		free(ime->test_buffer);
		ime->test_display=NULL;
		ime->test_buffer=NULL;
		return false;
	}
	lv_obj_clean(ime->test_screen);
	if(shell_ime_controller_build(ime,ime->test_screen)<0){
		lv_display_delete(ime->test_display);
		free(ime->test_buffer);
		ime->test_display=NULL;
		ime->test_buffer=NULL;
		ime->test_screen=NULL;
		return false;
	}
	lv_obj_update_layout(ime->test_screen);
	return true;
}

void shell_ime_controller_test_destroy(shell_ime*ime){
	if(!ime||!ime->test_display)return;
	lv_display_delete(ime->test_display);
	free(ime->test_buffer);
	ime->test_display=NULL;
	ime->test_buffer=NULL;
	ime->test_screen=NULL;
	for(size_t index=0;index<DESKTOP_SHELL_CONTROLLER_MAX_ITEMS;index++)
		ime->keys[index]=NULL;
}

int32_t shell_ime_controller_test_scroll_y(const shell_ime*ime){
	return ime&&ime->test_screen?lv_obj_get_scroll_y(ime->test_screen):0;
}

bool shell_ime_controller_test_activate(shell_ime*ime,size_t index){
	if(!ime||!ime->controller_profile||index>=ime->controller_profile->item_count||
		!ime->visible)return false;
	shell_ime_controller_focus(ime,index);
	ime->controller_session.selected=index;
	return desktop_shell_controller_session_event(
		&ime->controller_session,DESKTOP_SHELL_CONTROLLER_ACTIVATE,true,
		shell_ime_controller_emit,ime
	);
}
