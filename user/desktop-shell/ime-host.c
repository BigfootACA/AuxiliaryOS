/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ime-host.h"
#include"keyboard-grid.h"
#include<gui/lvgl-material.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static void shell_ime_send(shell_ime*ime,uint32_t keycode,bool shift){
	if(!ime||!keycode)return;
	if(shift)(void)gui_wm_client_inject_key(ime->wm_path,KEY_LEFTSHIFT,true);
	(void)gui_wm_client_inject_key(ime->wm_path,keycode,true);
	(void)gui_wm_client_inject_key(ime->wm_path,keycode,false);
	if(shift)(void)gui_wm_client_inject_key(ime->wm_path,KEY_LEFTSHIFT,false);
}

static void shell_ime_keyboard_event(lv_event_t*event){
	shell_ime*ime=lv_event_get_user_data(event);
	uint32_t keycode;
	bool shift;
	uint16_t button;
	const char*text;
	lv_obj_t*keyboard;
	if(!ime||!ime->visible)return;
	keyboard=lv_event_get_target(event);
	button=lv_keyboard_get_selected_btn(keyboard);
	text=lv_keyboard_get_button_text(keyboard,button);
	if(!text||!text[0])return;
	lv_keyboard_def_event_cb(event);
	if(!strcmp(text,LV_SYMBOL_BACKSPACE)||!strcmp(text,"Backspace"))
		shell_ime_send(ime,KEY_BACKSPACE,false);
	else if(!strcmp(text,LV_SYMBOL_NEW_LINE)||!strcmp(text,"Enter")||text[0]=='\n')
		shell_ime_send(ime,KEY_ENTER,false);
	else if(!strcmp(text,LV_SYMBOL_LEFT))shell_ime_send(ime,KEY_LEFT,false);
	else if(!strcmp(text,LV_SYMBOL_RIGHT))shell_ime_send(ime,KEY_RIGHT,false);
	else if(!strcmp(text,LV_SYMBOL_KEYBOARD)||!strcmp(text,LV_SYMBOL_CLOSE)||
		!strcmp(text,LV_SYMBOL_OK)||!strcmp(text,"ABC")||!strcmp(text,"abc")||
		!strcmp(text,"1#"))
		return;
	else if(desktop_shell_keyboard_key_for_label(text,&keycode,&shift))
		shell_ime_send(ime,keycode,shift);
	if(ime->textarea)lv_textarea_set_text(ime->textarea,"");
}

static void shell_ime_control_event(lv_event_t*event){
	shell_ime*ime=lv_event_get_user_data(event);
	if(!ime||!ime->visible)return;
	if(lv_event_get_code(event)==LV_EVENT_READY){
		shell_ime_send(ime,KEY_ENTER,false);
		if(ime->textarea)lv_textarea_set_text(ime->textarea,"");
	}else if(lv_event_get_code(event)==LV_EVENT_CANCEL){
		(void)gui_wm_client_ime_request(ime->wm_path,false);
		(void)gui_wm_client_ime_hide(ime->wm_path,0);
	}
}

static void shell_ime_layout(shell_ime*ime){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
	int32_t top=(int32_t)shell_prefs_scale(4U,ime->dpi);
	int32_t field=(int32_t)shell_prefs_scale(36U,ime->dpi);
	int32_t gap=(int32_t)shell_prefs_scale(4U,ime->dpi);
	int32_t keyboard=(int32_t)ime->height-top-field-gap;
	if(keyboard<0)keyboard=0;
	if(!screen||!ime->textarea||!ime->keyboard)return;
	lv_obj_set_size(ime->textarea,LV_PCT(100),field);
	lv_obj_align(ime->textarea,LV_ALIGN_TOP_MID,0,top);
	lv_obj_set_size(ime->keyboard,LV_PCT(100),keyboard);
	lv_obj_align(ime->keyboard,LV_ALIGN_BOTTOM_MID,0,0);
	lv_obj_invalidate(screen);
}

static int shell_ime_build_controls(shell_ime*ime){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
	if(!screen){errno=EINVAL;return -1;}
	ime->textarea=lv_textarea_create(screen);
	if(!ime->textarea){errno=ENOMEM;return -1;}
	lv_textarea_set_one_line(ime->textarea,true);
	lv_textarea_set_placeholder_text(ime->textarea,"Type here");
	ime->keyboard=lv_keyboard_create(screen);
	if(!ime->keyboard){errno=ENOMEM;return -1;}
	if(!lv_obj_remove_event_cb(ime->keyboard,lv_keyboard_def_event_cb)){
		errno=EINVAL;
		return -1;
	}
	lv_keyboard_set_textarea(ime->keyboard,ime->textarea);
	lv_obj_add_event_cb(
		ime->keyboard,shell_ime_keyboard_event,LV_EVENT_VALUE_CHANGED,ime
	);
	lv_obj_add_event_cb(ime->keyboard,shell_ime_control_event,LV_EVENT_READY,ime);
	lv_obj_add_event_cb(ime->keyboard,shell_ime_control_event,LV_EVENT_CANCEL,ime);
	return 0;
}

int shell_ime_open(
	shell_ime*ime,unsigned output,uint32_t dpi,uint32_t width,uint32_t height,
	uint32_t y,const char*wm_path
){
	struct aux_lv_window_create options;
	lv_obj_t*screen;
	if(!ime||!width||!height){errno=EINVAL;return -1;}
	memset(ime,0,sizeof(*ime));
	ime->output=output;
	ime->dpi=dpi?dpi:SHELL_PREFS_DPI_DEFAULT;
	ime->width=width;
	ime->height=height;
	ime->y=y;
	ime->wm_path=wm_path?wm_path:WM_BUS_PATH;
	options=(struct aux_lv_window_create){
		.output=output,
		.x=0,
		.y=(int64_t)y,
		.width=width,
		.height=height,
		.dpi=ime->dpi,
		.title="System IME",
		.role=WINDOW_ROLE_IME,
		.no_keyboard_focus=true,
	};
	ime->window=aux_lv_window_create(&options);
	if(!ime->window)return -1;
	screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
	/* Opaque: on a desktop it lies over windows and the dock, not beside them. */
	lv_obj_set_style_bg_color(screen,aux_m3_scheme_current()->surface_container,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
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
	bool dpi_changed;
	if(!ime||!ime->window)return;
	ime->width=width;
	ime->height=height;
	ime->y=y;
	dpi_changed=ime->dpi!=shell_prefs_ui_dpi();
	if(dpi_changed){
		ime->dpi=shell_prefs_ui_dpi();
		aux_lv_window_set_dpi(ime->window,ime->dpi);
	}
	(void)gui_window_client_move(
		aux_lv_window_client(ime->window),0,(int64_t)y,10
	);
	(void)aux_lv_window_resize(ime->window,width,height,11);
	if(dpi_changed){
		lv_obj_t*screen;
		screen=(lv_obj_t*)aux_lv_window_screen(ime->window);
		if(!screen)return;
		lv_obj_clean(screen);
		ime->textarea=NULL;
		ime->keyboard=NULL;
		if(shell_ime_build_controls(ime)<0)return;
	}
	shell_ime_layout(ime);
}

void shell_ime_show(shell_ime*ime,uint32_t target_window,uint64_t birth){
	if(!ime||!ime->window)return;
	if(ime->visible&&ime->target_window==target_window)return;
	ime->visible=true;
	ime->target_window=target_window;
	if(target_window)
		(void)gui_wm_client_activate(ime->wm_path,target_window,birth);
	(void)gui_window_client_set_visible(aux_lv_window_client(ime->window),true,12);
	(void)gui_window_client_restack(
		aux_lv_window_client(ime->window),WINDOW_RESTACK_RAISE,13
	);
	aux_lv_window_set_refresh(ime->window,true);
	aux_lv_window_become_default(ime->window);
	aux_lv_tick(16);
	aux_lv_timer_handler();
	(void)aux_lv_window_present(ime->window);
}

void shell_ime_hide(shell_ime*ime){
	if(!ime||!ime->window||!ime->visible)return;
	ime->visible=false;
	ime->target_window=0;
	(void)gui_window_client_set_visible(aux_lv_window_client(ime->window),false,14);
	(void)gui_window_client_restack(
		aux_lv_window_client(ime->window),WINDOW_RESTACK_LOWER,15
	);
	aux_lv_window_set_refresh(ime->window,false);
}

int shell_ime_poll(shell_ime*ime,int timeout_ms){
	if(!ime||!ime->window||!ime->visible)return 0;
	return aux_lv_window_poll(ime->window,timeout_ms);
}
