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

static void shell_ime_send(shell_ime*ime,uint32_t keycode,bool shift){
	if(!ime||!ime->target_window||!keycode)return;
	if(ime->controller){
		if(shift)(void)gui_wm_client_send_key(
			ime->wm_path,ime->target_window,ime->target_birth,KEY_LEFTSHIFT,true
		);
		(void)gui_wm_client_send_key(
			ime->wm_path,ime->target_window,ime->target_birth,keycode,true
		);
		(void)gui_wm_client_send_key(
			ime->wm_path,ime->target_window,ime->target_birth,keycode,false
		);
		if(shift)(void)gui_wm_client_send_key(
			ime->wm_path,ime->target_window,ime->target_birth,KEY_LEFTSHIFT,false
		);
		return;
	}
	if(shift)(void)gui_wm_client_inject_key(ime->wm_path,KEY_LEFTSHIFT,true);
	(void)gui_wm_client_inject_key(ime->wm_path,keycode,true);
	(void)gui_wm_client_inject_key(ime->wm_path,keycode,false);
	if(shift)(void)gui_wm_client_inject_key(ime->wm_path,KEY_LEFTSHIFT,false);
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
	lv_obj_set_style_anim_duration(ime->textarea,0,LV_PART_CURSOR);
	lv_obj_set_style_anim_duration(ime->textarea, 0,
				       LV_PART_CURSOR | LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(ime->textarea, 0,
				       LV_PART_CURSOR | LV_STATE_FOCUSED |
				       LV_STATE_FOCUS_KEY);
	lv_anim_delete(ime->textarea,NULL);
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
	lv_obj_set_style_bg_color(screen,aux_m3_scheme_current()->surface_container,0);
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
		ime->textarea=NULL;
		ime->keyboard=NULL;
		if(shell_ime_build_controls(ime)<0)return;
	}
	if(!ime->controller)shell_ime_layout(ime);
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
	if(need_present){
		aux_lv_window_become_default(ime->window);
		aux_lv_tick(16);
		aux_lv_timer_handler();
		if(aux_lv_window_present(ime->window)==0)ime->rendered=true;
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
