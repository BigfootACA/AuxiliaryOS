/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static uint32_t calculator_event_hit(
	const calculator_app*app,const struct window_event*event
){
	if(event->input.local_x<INT32_MIN||event->input.local_x>INT32_MAX||
		event->input.local_y<INT32_MIN||event->input.local_y>INT32_MAX)
		return CALCULATOR_BUTTON_NONE;
	return calculator_layout_hit(
		&app->layout,(gui_point){(int32_t)event->input.local_x,(int32_t)event->input.local_y}
	);
}

static void calculator_cancel_press(calculator_app*app,bool clear_hover){
	if(app->pressed_button!=CALCULATOR_BUTTON_NONE||
		(clear_hover&&app->hover_button!=CALCULATOR_BUTTON_NONE))app->model.dirty=true;
	app->pressed_button=CALCULATOR_BUTTON_NONE;
	if(clear_hover)app->hover_button=CALCULATOR_BUTTON_NONE;
	app->touch_pressed=false;
}

static void calculator_keyboard_reset_app(calculator_app*app){
	calculator_keyboard_reset(&app->keyboard);
}

static int calculator_activate(calculator_app*app,uint32_t index){
	if(index>=CALCULATOR_BUTTON_COUNT)return 0;
	return calculator_model_apply(&app->model,calculator_buttons[index].action);
}

static void calculator_focus_button(calculator_app*app,uint32_t index){
	if(index>=CALCULATOR_BUTTON_COUNT)return;
	if(app->accessibility_focused_button!=index)app->model.dirty=true;
	app->accessibility_focused_button=index;
}

static int calculator_key(calculator_app*app,uint16_t code,int32_t value){
	calculator_action action;
	int result=calculator_keyboard_translate(&app->keyboard,code,value,&action);
	if(result<0)return -1;
	if(result==CALCULATOR_KEY_QUIT){app->running=false;return 1;}
	if(result==CALCULATOR_KEY_ACTION)return calculator_model_apply(&app->model,action);
	return 0;
}

static int calculator_pointer_motion(calculator_app*app,const struct window_event*event){
	uint32_t hit=calculator_event_hit(app,event);
	if(hit==app->hover_button)return 0;
	app->hover_button=hit;
	app->model.dirty=true;
	return 1;
}

static int calculator_pointer_button(calculator_app*app,const struct window_event*event){
	uint32_t hit;
	if(event->input.input_code!=BTN_LEFT)return 0;
	hit=calculator_event_hit(app,event);
	if(event->input.input_value){
		calculator_focus_button(app,hit);
		app->pressed_button=hit;
		app->hover_button=hit;
		app->model.dirty=true;
		return 1;
	}
	if(app->pressed_button==CALCULATOR_BUTTON_NONE)return 0;
	{
		uint32_t pressed=app->pressed_button;
		calculator_cancel_press(app,false);
		app->hover_button=hit;
		if(pressed==hit)return calculator_activate(app,hit);
	}
	return 1;
}

static int calculator_touch(calculator_app*app,const struct window_event*event){
	uint32_t hit=calculator_event_hit(app,event);
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		if(app->touch_pressed)return 0;
		app->touch_pressed=true;
		app->touch_slot=event->input.slot;
		calculator_focus_button(app,hit);
		app->pressed_button=hit;
		app->hover_button=hit;
		app->model.dirty=true;
		return 1;
	}
	if(!app->touch_pressed||event->input.slot!=app->touch_slot)return 0;
	if(event->type==WINDOW_EVENT_TOUCH_MOTION){
		if(hit==app->hover_button)return 0;
		app->hover_button=hit;
		app->model.dirty=true;
		return 1;
	}
	if(event->type==WINDOW_EVENT_TOUCH_UP){
		uint32_t pressed=app->pressed_button;
		calculator_cancel_press(app,true);
		if(pressed==hit&&hit!=CALCULATOR_BUTTON_NONE)return calculator_activate(app,hit);
		return 1;
	}
	calculator_cancel_press(app,true);
	return 1;
}

int calculator_handle_event(calculator_app*app,const struct window_event*event){
	if(!app||!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return calculator_accessibility_handle_event(app,event);
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		calculator_keyboard_reset_app(app);
		calculator_cancel_press(app,true);
	}
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:
		if(!gui_window_client_event_replaces_buffer(&app->window,event))return 0;
		return calculator_app_reconfigure(app);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false;
		app->running=false;
		calculator_keyboard_reset_app(app);
		calculator_cancel_press(app,true);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true;
		app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false;
		calculator_keyboard_reset_app(app);
		calculator_cancel_press(app,false);
		app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:calculator_keyboard_reset_app(app);return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->focused||event->input.input_type!=EV_KEY)return 0;
		return calculator_key(app,event->input.input_code,event->input.input_value);
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_MOTION:
		return calculator_pointer_motion(app,event);
	case WINDOW_EVENT_POINTER_BUTTON:return calculator_pointer_button(app,event);
	case WINDOW_EVENT_POINTER_LEAVE:
		if(app->hover_button!=CALCULATOR_BUTTON_NONE){
			app->hover_button=CALCULATOR_BUTTON_NONE;
			app->model.dirty=true;
			return 1;
		}
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:calculator_cancel_press(app,true);return 1;
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:return calculator_touch(app,event);
	case WINDOW_EVENT_TOUCH_CANCEL:calculator_cancel_press(app,true);return 1;
	default:return 0;
	}
}
