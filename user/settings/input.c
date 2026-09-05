/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static bool settings_source_event(uint32_t type){
	switch(type){
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:return true;
	default:return false;
	}
}

static void settings_cancel_press(settings_app*app){
	if(app->pressed_hit!=SETTINGS_HIT_NONE||app->touch_pressed)
		app->model.dirty=true;
	app->pressed_hit=SETTINGS_HIT_NONE;
	app->touch_pressed=false;
}

static void settings_focus_hit(settings_app*app,uint32_t hit){
	if(hit==SETTINGS_HIT_NONE)return;
	if(app->accessibility_focused_hit!=hit)app->model.dirty=true;
	app->accessibility_focused_hit=hit;
}

static void settings_refresh_current(settings_app*app){
	if(app->model.page==SETTINGS_PAGE_NETWORK||
		app->model.page==SETTINGS_PAGE_SYSTEM)
		(void)settings_model_refresh(&app->model,app->model.page);
}

int settings_activate_hit(settings_app*app,uint32_t hit){
	if(hit>=SETTINGS_HIT_PAGE_BASE&&
		hit<SETTINGS_HIT_PAGE_BASE+SETTINGS_PAGE_COUNT){
		settings_page page=(settings_page)(hit-SETTINGS_HIT_PAGE_BASE);
		int result=settings_model_set_page(&app->model,page);
		if(result<0)return -1;
		if(result>0&&((page==SETTINGS_PAGE_NETWORK&&!app->model.network_valid)||
			(page==SETTINGS_PAGE_SYSTEM&&!app->model.system_valid)))
			(void)settings_model_refresh(&app->model,page);
		return result;
	}
	if(app->model.page==SETTINGS_PAGE_DISPLAY&&
		hit>=SETTINGS_HIT_THEME_BASE&&
		hit<SETTINGS_HIT_THEME_BASE+SETTINGS_THEME_COUNT)
		return settings_model_set_theme(
			&app->model,(settings_theme_mode)(hit-SETTINGS_HIT_THEME_BASE)
		);
	if(app->model.page==SETTINGS_PAGE_DISPLAY&&
		hit>=SETTINGS_HIT_DENSITY_BASE&&
		hit<SETTINGS_HIT_DENSITY_BASE+SETTINGS_DENSITY_COUNT)
		return settings_model_set_density(
			&app->model,(gui_theme_density)(hit-SETTINGS_HIT_DENSITY_BASE)
		);
	if(hit==SETTINGS_HIT_REFRESH&&
		(app->model.page==SETTINGS_PAGE_NETWORK||
		app->model.page==SETTINGS_PAGE_SYSTEM)){
		settings_refresh_current(app);
		return 1;
	}
	return 0;
}

static int settings_key(settings_app*app,uint16_t code,int32_t value){
	settings_page page=app->model.page;
	if(value!=1)return 0;
	switch(code){
	case KEY_ESC:app->running=false;return 1;
	case KEY_1:return settings_model_set_page(&app->model,SETTINGS_PAGE_DISPLAY);
	case KEY_2:return settings_model_set_page(&app->model,SETTINGS_PAGE_INPUT);
	case KEY_3:
		if(settings_model_set_page(&app->model,SETTINGS_PAGE_NETWORK)<0)return -1;
		if(!app->model.network_valid)
			(void)settings_model_refresh(&app->model,SETTINGS_PAGE_NETWORK);
		return 1;
	case KEY_4:
		if(settings_model_set_page(&app->model,SETTINGS_PAGE_SYSTEM)<0)return -1;
		if(!app->model.system_valid)
			(void)settings_model_refresh(&app->model,SETTINGS_PAGE_SYSTEM);
		return 1;
	case KEY_UP:case KEY_LEFT:
		page=page? page-1:(settings_page)(SETTINGS_PAGE_COUNT-1);
		break;
	case KEY_DOWN:case KEY_RIGHT:case KEY_TAB:
		page=(settings_page)((page+1)%SETTINGS_PAGE_COUNT);
		break;
	case KEY_R:settings_refresh_current(app);return 1;
	default:return 0;
	}
	if(settings_model_set_page(&app->model,page)<0)return -1;
	if((page==SETTINGS_PAGE_NETWORK&&!app->model.network_valid)||
		(page==SETTINGS_PAGE_SYSTEM&&!app->model.system_valid))
		(void)settings_model_refresh(&app->model,page);
	return 1;
}

static int settings_pointer_motion(settings_app*app,const struct window_event*event){
	uint32_t hit=settings_layout_hit(
		&app->layout,(gui_point){(int32_t)event->input.local_x,(int32_t)event->input.local_y}
	);
	if(hit==app->hover_hit)return 0;
	app->hover_hit=hit,app->model.dirty=true;
	return 1;
}

static int settings_pointer_button(settings_app*app,const struct window_event*event){
	uint32_t hit;
	if(event->input.input_code!=BTN_LEFT)return 0;
	hit=settings_layout_hit(
		&app->layout,(gui_point){(int32_t)event->input.local_x,(int32_t)event->input.local_y}
	);
	if(event->input.input_value){
		settings_focus_hit(app,hit);
		app->pressed_hit=hit,app->hover_hit=hit,app->model.dirty=true;
		return 1;
	}
	if(app->pressed_hit==hit&&hit!=SETTINGS_HIT_NONE){
		int result=settings_activate_hit(app,hit);
		settings_cancel_press(app);
		return result;
	}
	settings_cancel_press(app);
	return 0;
}

static int settings_touch(settings_app*app,const struct window_event*event){
	uint32_t hit=settings_layout_hit(
		&app->layout,(gui_point){(int32_t)event->input.local_x,(int32_t)event->input.local_y}
	);
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		settings_focus_hit(app,hit);
		app->touch_pressed=true,app->touch_slot=event->input.slot;
		app->pressed_hit=hit,app->hover_hit=hit,app->model.dirty=true;
		return 1;
	}
	if(!app->touch_pressed||event->input.slot!=app->touch_slot)return 0;
	if(event->type==WINDOW_EVENT_TOUCH_MOTION){
		if(hit!=app->hover_hit)app->hover_hit=hit,app->model.dirty=true;
		return 1;
	}
	if(event->type==WINDOW_EVENT_TOUCH_UP&&
		app->pressed_hit==hit&&hit!=SETTINGS_HIT_NONE){
		int result=settings_activate_hit(app,hit);
		settings_cancel_press(app);
		return result;
	}
	settings_cancel_press(app);
	return 0;
}

int settings_handle_event(
	settings_app*app,const struct window_event*event
){
	if(!app||!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return settings_accessibility_handle_event(app,event);
	if(event->flags&WINDOW_EVENT_OVERFLOW)settings_cancel_press(app);
	if(settings_source_event(event->type)&&
		settings_model_observe_input(&app->model,event)<0)return -1;
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:
		if(!gui_window_client_event_replaces_buffer(&app->window,event))return 0;
		return settings_app_reconfigure(app);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false,app->running=false;
		settings_cancel_press(app);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->model.focused=true,app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->model.focused=false,app->model.dirty=true;
		settings_cancel_press(app);
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:settings_cancel_press(app);return 1;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->model.focused||event->input.input_type!=EV_KEY)return 0;
		return settings_key(app,event->input.input_code,event->input.input_value);
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_MOTION:
		return settings_pointer_motion(app,event);
	case WINDOW_EVENT_POINTER_BUTTON:return settings_pointer_button(app,event);
	case WINDOW_EVENT_POINTER_LEAVE:
		if(app->hover_hit!=SETTINGS_HIT_NONE)
			app->hover_hit=SETTINGS_HIT_NONE,app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_POINTER_CANCEL:settings_cancel_press(app);return 1;
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:return settings_touch(app,event);
	case WINDOW_EVENT_TOUCH_CANCEL:settings_cancel_press(app);return 1;
	default:return 0;
	}
}
