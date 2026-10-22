/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>

#define TERMINAL_WHEEL_REPORT_LIMIT 512U

static bool terminal_mouse_reporting(const terminal_app*app){
	return app->screen.mouse_mode!=GUI_TERMINAL_MOUSE_DISABLED;
}

static void terminal_pointer_cell(
	const terminal_app*app,const struct window_event_input*input,
	unsigned*column,unsigned*row
){
	int64_t x=input->local_x-app->terminal_frame.x;
	int64_t y=input->local_y-app->terminal_frame.y;
	uint64_t cell_column,cell_row;
	if(x<0)x=0;
	if(y<0)y=0;
	cell_column=app->cell_width?(uint64_t)x/app->cell_width:0;
	cell_row=app->cell_height?(uint64_t)y/app->cell_height:0;
	if(cell_column>=app->screen.columns)cell_column=app->screen.columns-1;
	if(cell_row>=app->screen.rows)cell_row=app->screen.rows-1;
	*column=(unsigned)cell_column,*row=(unsigned)cell_row;
}

static unsigned terminal_pointer_modifiers(const terminal_app*app){
	return (app->shift?4U:0U)|(app->alt?8U:0U)|(app->control?16U:0U);
}

static int terminal_pointer_report(
	terminal_app*app,unsigned code,unsigned column,unsigned row,bool release,
	bool motion
){
	char report[96];
	int length;
	unsigned modifiers=terminal_pointer_modifiers(app);
	if(motion)code|=32U;
	if(app->screen.mouse_sgr){
		code|=modifiers;
		length=snprintf(
			report,sizeof(report),"\033[<%u;%u;%u%c",code,column+1,row+1,release?'m':'M'
		);
		if(length<0||(size_t)length>=sizeof(report)){errno=EOVERFLOW;return -1;}
		return terminal_app_queue_input(app,report,(size_t)length);
	}
	if(release)code=3U;
	code|=modifiers;
	if(column>222)column=222;
	if(row>222)row=222;
	if(code>223)code=223;
	report[0]='\033',report[1]='[',report[2]='M';
	report[3]=(char)(32U+code),report[4]=(char)(33U+column),report[5]=(char)(33U+row);
	return terminal_app_queue_input(app,report,6);
}

static int terminal_pointer_wheel_reports(
	terminal_app*app,int steps,unsigned column,unsigned row
){
	uint64_t count=steps<0?(uint64_t)(-(int64_t)steps):(uint64_t)steps;
	unsigned code=steps>0?64U:65U;
	if(count>TERMINAL_WHEEL_REPORT_LIMIT)count=TERMINAL_WHEEL_REPORT_LIMIT;
	for(uint64_t index=0;index<count;index++)
		if(terminal_pointer_report(app,code,column,row,false,false)<0)return -1;
	return 0;
}

static bool terminal_pointer_motion_allowed(
	const terminal_app*app,bool motion
){
	if(!motion)return true;
	switch(app->screen.mouse_mode){
	case GUI_TERMINAL_MOUSE_DRAG:return app->pointer_buttons!=0;
	case GUI_TERMINAL_MOUSE_ANY:return true;
	default:return false;
	}
}

static bool terminal_pointer_button(uint16_t code,unsigned*button){
	switch(code){
	case BTN_LEFT:*button=0;return true;
	case BTN_MIDDLE:*button=1;return true;
	case BTN_RIGHT:*button=2;return true;
	default:return false;
	}
}

static unsigned terminal_pointer_pressed_button(const terminal_app*app){
	for(unsigned button=0;button<3;button++)
		if(app->pointer_buttons&(1U<<button))return button;
	return 3;
}

static int terminal_pointer_axis_steps(
	terminal_app*app,const struct window_event_input*input
){
	if(input->input_type&&input->input_type!=EV_REL)return 0;
	if(input->input_code!=REL_WHEEL&&input->input_code!=REL_WHEEL_HI_RES)return 0;
	return gui_scroll_axis_input_steps(
		&app->wheel_input,input->input_code,input->input_value
	);
}

static int terminal_pointer_local_selection(
	terminal_app*app,const struct window_event*event
){
	const struct window_event_input*input=&event->input;
	int steps;
	switch(event->type){
	case WINDOW_EVENT_POINTER_MOTION:
		return terminal_app_selection_update(app,input->local_x,input->local_y,0,false);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(input->input_code!=BTN_LEFT)return 0;
		if(input->input_value)return terminal_app_selection_begin(
			app,input->local_x,input->local_y,0,false
		);
		return terminal_app_selection_end(app,input->local_x,input->local_y,0,false);
	case WINDOW_EVENT_POINTER_AXIS:
		steps=terminal_pointer_axis_steps(app,input);
		return steps?terminal_app_scroll(app,(int64_t)steps*3):0;
	case WINDOW_EVENT_POINTER_CANCEL:terminal_app_selection_cancel(app);return 0;
	default:return 0;
	}
}

int terminal_app_touch_event(
	terminal_app*app,const struct window_event*event
){
	const struct window_event_input*input;
	if(!app||!event){errno=EINVAL;return -1;}
	input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN:return terminal_app_selection_begin(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_MOTION:return terminal_app_selection_update(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_UP:return terminal_app_selection_end(
		app,input->local_x,input->local_y,input->slot,true
	);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!app->selecting||!app->touch_selecting||app->selection_slot!=input->slot)return 0;
		terminal_app_selection_cancel(app);
		return 0;
	default:return 0;
	}
}

int terminal_app_pointer_event(
	terminal_app*app,const struct window_event*event
){
	const struct window_event_input*input;
	unsigned column,row,code;
	int steps;
	bool release;
	if(!app||!event){errno=EINVAL;return -1;}
	input=&event->input;
	if(event->type==WINDOW_EVENT_POINTER_CANCEL){
		app->pointer_buttons=0;
		gui_scroll_axis_input_reset(&app->wheel_input);
		terminal_app_selection_cancel(app);
		return 0;
	}
	if(event->type==WINDOW_EVENT_POINTER_LEAVE)
		gui_scroll_axis_input_reset(&app->wheel_input);
	if(!terminal_mouse_reporting(app)||app->shift){
		app->pointer_buttons=0;
		return terminal_pointer_local_selection(app,event);
	}
	if(event->type==WINDOW_EVENT_POINTER_LEAVE||event->type==WINDOW_EVENT_POINTER_ENTER)return 0;
	terminal_pointer_cell(app,input,&column,&row);
	if(event->type==WINDOW_EVENT_POINTER_AXIS){
		steps=terminal_pointer_axis_steps(app,input);
		if(!steps||app->screen.mouse_mode==GUI_TERMINAL_MOUSE_X10)return 0;
		return terminal_pointer_wheel_reports(app,steps,column,row);
	}
	if(event->type==WINDOW_EVENT_POINTER_MOTION){
		if(!terminal_pointer_motion_allowed(app,true))return 0;
		code=terminal_pointer_pressed_button(app);
		return terminal_pointer_report(app,code,column,row,false,true);
	}
	if(event->type!=WINDOW_EVENT_POINTER_BUTTON)return 0;
	if(!terminal_pointer_button(input->input_code,&code))return 0;
	release=input->input_value==0;
	if(!release)app->pointer_buttons|=(uint8_t)(1U<<code);
	else app->pointer_buttons&=(uint8_t)~(1U<<code);
	if(app->screen.mouse_mode==GUI_TERMINAL_MOUSE_X10&&release)return 0;
	return terminal_pointer_report(app,code,column,row,release,false);
}
