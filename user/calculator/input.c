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

static void calculator_keyboard_reset(calculator_app*app){
	app->shift_left=false;
	app->shift_right=false;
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

static int calculator_key_action(calculator_app*app,calculator_action action){
	return calculator_model_apply(&app->model,action);
}

static int calculator_key(calculator_app*app,uint16_t code,int32_t value){
	bool pressed=value!=0;
	bool shift;
	if(code==KEY_LEFTSHIFT){app->shift_left=pressed;return 0;}
	if(code==KEY_RIGHTSHIFT){app->shift_right=pressed;return 0;}
	if(value!=1&&value!=2)return 0;
	shift=app->shift_left||app->shift_right;
	if(code>=KEY_1&&code<=KEY_9){
		if(shift&&code==KEY_8)return calculator_key_action(app,CALCULATOR_ACTION_MULTIPLY);
		if(shift&&code==KEY_9)return calculator_key_action(app,CALCULATOR_ACTION_LEFT_PAREN);
		if(shift)return 0;
		return calculator_key_action(
			app,(calculator_action)(CALCULATOR_ACTION_DIGIT_1+code-KEY_1)
		);
	}
	if(code==KEY_0)return calculator_key_action(
		app,shift?CALCULATOR_ACTION_RIGHT_PAREN:CALCULATOR_ACTION_DIGIT_0
	);
	switch(code){
	case KEY_KP0:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_0);
	case KEY_KP1:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_1);
	case KEY_KP2:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_2);
	case KEY_KP3:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_3);
	case KEY_KP4:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_4);
	case KEY_KP5:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_5);
	case KEY_KP6:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_6);
	case KEY_KP7:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_7);
	case KEY_KP8:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_8);
	case KEY_KP9:return calculator_key_action(app,CALCULATOR_ACTION_DIGIT_9);
	case KEY_DOT:case KEY_KPDOT:return calculator_key_action(app,CALCULATOR_ACTION_DECIMAL);
	case KEY_EQUAL:return calculator_key_action(
		app,shift?CALCULATOR_ACTION_ADD:CALCULATOR_ACTION_EQUALS
	);
	case KEY_KPEQUAL:case KEY_ENTER:case KEY_KPENTER:
		return calculator_key_action(app,CALCULATOR_ACTION_EQUALS);
	case KEY_MINUS:case KEY_KPMINUS:return calculator_key_action(app,CALCULATOR_ACTION_SUBTRACT);
	case KEY_KPPLUS:return calculator_key_action(app,CALCULATOR_ACTION_ADD);
	case KEY_KPASTERISK:return calculator_key_action(app,CALCULATOR_ACTION_MULTIPLY);
	case KEY_SLASH:case KEY_KPSLASH:return calculator_key_action(app,CALCULATOR_ACTION_DIVIDE);
	case KEY_KPLEFTPAREN:return calculator_key_action(app,CALCULATOR_ACTION_LEFT_PAREN);
	case KEY_KPRIGHTPAREN:return calculator_key_action(app,CALCULATOR_ACTION_RIGHT_PAREN);
	case KEY_BACKSPACE:return calculator_key_action(app,CALCULATOR_ACTION_BACKSPACE);
	case KEY_DELETE:case KEY_CLEAR:case KEY_C:return calculator_key_action(app,CALCULATOR_ACTION_CLEAR);
	case KEY_ESC:app->running=false;return 1;
	default:return 0;
	}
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
		calculator_keyboard_reset(app);
		calculator_cancel_press(app,true);
	}
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:return calculator_app_reconfigure(app);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false;
		app->running=false;
		calculator_keyboard_reset(app);
		calculator_cancel_press(app,true);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true;
		app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false;
		calculator_keyboard_reset(app);
		calculator_cancel_press(app,false);
		app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:calculator_keyboard_reset(app);return 0;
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
