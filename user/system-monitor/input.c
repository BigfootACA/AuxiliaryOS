/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static bool system_monitor_input_type(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static int32_t system_monitor_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static void system_monitor_input_reset(system_monitor_app*app){
	app->pointer_down=false,app->touch_active=false;
	app->pressed_hit=SYSTEM_MONITOR_HIT_NONE;
	app->shift_pressed=false,app->control_pressed=false;
}

static int system_monitor_action(system_monitor_app*app,uint32_t hit){
	int result;
	switch(hit){
	case SYSTEM_MONITOR_HIT_SORT_PID:
		return system_monitor_model_set_sort(&app->model,SYSTEM_MONITOR_SORT_PID);
	case SYSTEM_MONITOR_HIT_SORT_CPU:
		return system_monitor_model_set_sort(&app->model,SYSTEM_MONITOR_SORT_CPU);
	case SYSTEM_MONITOR_HIT_SORT_MEMORY:
		return system_monitor_model_set_sort(&app->model,SYSTEM_MONITOR_SORT_MEMORY);
	case SYSTEM_MONITOR_HIT_SORT_NAME:
		return system_monitor_model_set_sort(&app->model,SYSTEM_MONITOR_SORT_NAME);
	case SYSTEM_MONITOR_HIT_FILTER:
		app->filter_editing=true,app->model.dirty=true;
		return 1;
	case SYSTEM_MONITOR_HIT_PAUSE:
		return system_monitor_model_toggle_pause(&app->model);
	case SYSTEM_MONITOR_HIT_REFRESH:
		result=system_monitor_model_refresh(&app->model,true);
		return result<0?1:result;
	case SYSTEM_MONITOR_HIT_TERM:
	case SYSTEM_MONITOR_HIT_KILL:
		result=system_monitor_model_request_signal(
			&app->model,hit==SYSTEM_MONITOR_HIT_KILL?
			SYSTEM_MONITOR_CONFIRM_KILL:SYSTEM_MONITOR_CONFIRM_TERM
		);
		return result<0?1:result;
	case SYSTEM_MONITOR_HIT_CANCEL:
		return system_monitor_model_cancel_signal(&app->model);
	case SYSTEM_MONITOR_HIT_CONFIRM:
		result=system_monitor_model_confirm_signal(&app->model);
		if(result<0&&errno!=EAGAIN){
			snprintf(app->model.error,sizeof(app->model.error),
				"signal failed: %s",strerror(errno));
			app->model.dirty=true;
		}
		return result<0?1:result;
	default:return 0;
	}
}

static bool system_monitor_letter(uint16_t code,char*letter){
	static const char upper[]="qwertyuiop";
	static const char middle[]="asdfghjkl";
	static const char lower[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower[code-KEY_Z];return true;}
	return false;
}

static bool system_monitor_printable(
	const system_monitor_app*app,uint16_t code,char*character
){
	static const char digits[]="1234567890";
	char letter;
	if(system_monitor_letter(code,&letter)){
		*character=app->shift_pressed?(char)(letter-'a'+'A'):letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		*character=digits[code==KEY_0?9:code-KEY_1];
		return true;
	}
	switch(code){
	case KEY_SPACE:*character=' ';return true;
	case KEY_MINUS:*character=app->shift_pressed?'_':'-';return true;
	case KEY_DOT:*character='.';return true;
	default:return false;
	}
}

static int system_monitor_filter_key(system_monitor_app*app,uint16_t code){
	char filter[SYSTEM_MONITOR_FILTER_MAX],character;
	size_t length=strlen(app->model.filter);
	if(code==KEY_ESC||code==KEY_ENTER||code==KEY_KPENTER){
		app->filter_editing=false,app->model.dirty=true;
		return 1;
	}
	if(code==KEY_BACKSPACE){
		if(!length)return 0;
		strcpy(filter,app->model.filter),filter[length-1]='\0';
		return system_monitor_model_set_filter(&app->model,filter);
	}
	if(!system_monitor_printable(app,code,&character)||
		length>=sizeof(filter)-1)return 0;
	strcpy(filter,app->model.filter),filter[length]=character,filter[length+1]='\0';
	return system_monitor_model_set_filter(&app->model,filter);
}

static int system_monitor_key(
	system_monitor_app*app,uint16_t code,int32_t value
){
	bool pressed=value!=0;
	if(value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:app->shift_pressed=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:app->control_pressed=pressed;return 0;
	default:break;
	}
	if(!value)return 0;
	if(app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE){
		if(value!=1)return 0;
		if(code==KEY_ESC||code==KEY_BACK)
			return system_monitor_action(app,SYSTEM_MONITOR_HIT_CANCEL);
		if(code==KEY_ENTER||code==KEY_KPENTER)
			return system_monitor_action(app,SYSTEM_MONITOR_HIT_CONFIRM);
		return 0;
	}
	if(app->filter_editing)return system_monitor_filter_key(app,code);
	if(value!=1&&code!=KEY_UP&&code!=KEY_DOWN&&code!=KEY_PAGEUP&&
		code!=KEY_PAGEDOWN)return 0;
	if(code==KEY_SLASH||(code==KEY_F&&app->control_pressed)){
		app->filter_editing=true,app->model.dirty=true;
		return 1;
	}
	if(code==KEY_ESC&&app->model.filter[0])
		return system_monitor_model_set_filter(&app->model,"");
	if(code==KEY_ESC){app->running=false;return 1;}
	switch(code){
	case KEY_UP:return app->model.view_count?
		system_monitor_model_move_selection(&app->model,-1):0;
	case KEY_DOWN:return app->model.view_count?
		system_monitor_model_move_selection(&app->model,1):0;
	case KEY_PAGEUP:return app->model.view_count?
		system_monitor_model_move_selection(
			&app->model,-(int64_t)(app->model.visible_rows?:1)
		):0;
	case KEY_PAGEDOWN:return app->model.view_count?
		system_monitor_model_move_selection(
			&app->model,(int64_t)(app->model.visible_rows?:1)
		):0;
	case KEY_HOME:
		return app->model.view_count?system_monitor_model_select(&app->model,0):0;
	case KEY_END:
		return app->model.view_count?system_monitor_model_select(
			&app->model,app->model.view_count-1
		):0;
	case KEY_P:return system_monitor_action(app,SYSTEM_MONITOR_HIT_PAUSE);
	case KEY_R:case KEY_F5:
		return system_monitor_action(app,SYSTEM_MONITOR_HIT_REFRESH);
	case KEY_T:return system_monitor_action(app,SYSTEM_MONITOR_HIT_TERM);
	case KEY_K:return system_monitor_action(app,SYSTEM_MONITOR_HIT_KILL);
	case KEY_1:return system_monitor_action(app,SYSTEM_MONITOR_HIT_SORT_CPU);
	case KEY_2:return system_monitor_action(app,SYSTEM_MONITOR_HIT_SORT_MEMORY);
	case KEY_3:return system_monitor_action(app,SYSTEM_MONITOR_HIT_SORT_PID);
	case KEY_4:return system_monitor_action(app,SYSTEM_MONITOR_HIT_SORT_NAME);
	default:return 0;
	}
}

static uint32_t system_monitor_point_hit(
	const system_monitor_app*app,gui_point point
){
	if(app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE){
		if(gui_rect_contains(&app->layout.cancel_button,point))
			return SYSTEM_MONITOR_HIT_CANCEL;
		if(gui_rect_contains(&app->layout.confirm_button,point))
			return SYSTEM_MONITOR_HIT_CONFIRM;
		return SYSTEM_MONITOR_HIT_NONE;
	}
	return system_monitor_layout_hit(&app->layout,point);
}

static int system_monitor_pointer_button(
	system_monitor_app*app,const struct window_event_input*input,bool touch,
	bool pressed
){
	gui_point point={
		system_monitor_coordinate(input->local_x),
		system_monitor_coordinate(input->local_y),
	};
	uint32_t hit;
	size_t row;
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	hit=system_monitor_point_hit(app,point);
	if(pressed){
		app->pointer_down=true,app->pressed_hit=hit,app->model.dirty=true;
		if(app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE)return 1;
		row=system_monitor_layout_row(app,point);
		if(row!=SYSTEM_MONITOR_NO_INDEX)return system_monitor_model_select(
			&app->model,row
		);
		return 1;
	}
	if(!app->pointer_down)return 0;
	app->pointer_down=false;
	if(hit==app->pressed_hit&&hit!=SYSTEM_MONITOR_HIT_NONE){
		app->pressed_hit=SYSTEM_MONITOR_HIT_NONE,app->model.dirty=true;
		return system_monitor_action(app,hit);
	}
	app->pressed_hit=SYSTEM_MONITOR_HIT_NONE,app->model.dirty=true;
	return 1;
}

static bool system_monitor_directed_input(
	const system_monitor_app*app,const struct window_event*event
){
	if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return false;
	return !app->window.info_valid||event->window_id==app->window.info.id;
}

static bool system_monitor_input_event(uint32_t type){
	return type>=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&type<=WINDOW_EVENT_TOUCH_CANCEL;
}

int system_monitor_handle_event(
	system_monitor_app*app,const struct window_event*event
){
	const struct window_event_input*input;
	if(!app||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return system_monitor_accessibility_handle_event(
			&app->accessibility,app,event
		);
	if(system_monitor_input_event(event->type)&&
		!system_monitor_directed_input(app,event))return 0;
	if(event->flags&WINDOW_EVENT_OVERFLOW)system_monitor_input_reset(app);
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:return system_monitor_app_reconfigure(app);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false,app->running=false;
		system_monitor_input_reset(app);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->model.focused=true,app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->model.focused=false,app->filter_editing=false;
		system_monitor_input_reset(app),app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:system_monitor_input_reset(app);return 1;
	default:break;
	}
	input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->model.focused||!system_monitor_input_type(input,EV_KEY))return 0;
		return system_monitor_key(app,input->input_code,input->input_value);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(!system_monitor_input_type(input,EV_KEY)||
			input->input_value<0||input->input_value>1)return 0;
		return system_monitor_pointer_button(
			app,input,false,input->input_value!=0
		);
	case WINDOW_EVENT_POINTER_AXIS:
		if(app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE)return 0;
		if(!system_monitor_input_type(input,EV_REL)||
			(input->input_code!=REL_WHEEL&&input->input_code!=REL_WHEEL_HI_RES)||
			!input->input_value)return 0;
		return system_monitor_model_scroll(
			&app->model,input->input_value>0?-3:3
		);
	case WINDOW_EVENT_POINTER_CANCEL:
		app->pointer_down=false,app->pressed_hit=SYSTEM_MONITOR_HIT_NONE;
		app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(app->touch_active)return 0;
		app->touch_active=true,app->touch_slot=input->slot;
		return system_monitor_pointer_button(app,input,true,true);
	case WINDOW_EVENT_TOUCH_UP:
		if(!app->touch_active||input->slot!=app->touch_slot)return 0;
		app->touch_active=false;
		return system_monitor_pointer_button(app,input,true,false);
	case WINDOW_EVENT_TOUCH_CANCEL:
		app->touch_active=false,app->pointer_down=false;
		app->pressed_hit=SYSTEM_MONITOR_HIT_NONE,app->model.dirty=true;
		return 1;
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:case WINDOW_EVENT_TOUCH_MOTION:return 0;
	default:return 0;
	}
}
