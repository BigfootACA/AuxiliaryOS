/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<time.h>

#define TERMINAL_WHEEL_REPORT_LIMIT 512U

static bool terminal_mouse_reporting(const terminal_app*app){
	return app->screen.mouse_mode!=GUI_TERMINAL_MOUSE_DISABLED;
}

static void terminal_pointer_cell(
	const terminal_app*app,const struct window_event_input*input,
	unsigned*column,unsigned*row
){
	int64_t x = input->local_x - app->terminal_frame.x;
	int64_t y = input->local_y - app->terminal_frame.y - app->scroll_pixels;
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

uint64_t terminal_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static bool terminal_word(uint32_t code){
	return code>127||(code>='a'&&code<='z')||(code>='A'&&code<='Z')||
		(code>='0'&&code<='9')||code=='_';
}

static int terminal_touch_select(terminal_app*app,unsigned index){
	if(terminal_app_selection_begin(app,app->touch[index].x,app->touch[index].y,
		app->touch[index].slot,true)<0)return -1;
	const gui_terminal_cell*line=terminal_line_at(app,app->selection_anchor.line);
	if(line&&terminal_word(line[app->selection_anchor.column].code)){
		while(app->selection_anchor.column&&terminal_word(line[app->selection_anchor.column-1].code))
			app->selection_anchor.column--;
		while(app->selection_focus.column+1<app->screen.columns&&
			terminal_word(line[app->selection_focus.column+1].code))app->selection_focus.column++;
	}
	terminal_app_selection_apply(app);
	app->touch_time=0,app->tap_time=0,app->velocity=0;
	return 0;
}

static bool terminal_touch_handle(terminal_app*app,int64_t x,int64_t y){
	if(!app->selection_handles||!terminal_selection_available(app))return false;
	terminal_selection_point points[2]={app->selection_anchor,app->selection_focus};
	uint64_t top=app->history_sequence-app->view_offset;
	for(unsigned i=0;i<2;i++){
		if(points[i].line<top||points[i].line>=top+app->screen.rows)continue;
		int64_t hx = app->terminal_frame.x +
			(int64_t)(points[i].column + (i ? 1 : 0)) * app->cell_width;
		int64_t hy = app->terminal_frame.y + app->scroll_pixels +
			(int64_t)(points[i].line - top + 1) * app->cell_height;
		if(llabs(x-hx)<=app->cell_height&&llabs(y-hy)<=app->cell_height){
			app->handle_anchor=!i;
			return true;
		}
	}
	return false;
}

static int terminal_touch_scroll(terminal_app *app, int64_t pixels)
{
	int64_t cell_h = (int64_t)app->cell_height;
	int64_t max_px, cur_px, next_px, target_sub;
	size_t target_offset;

	if (!cell_h || !pixels)
		return 0;
	max_px = (app->screen.alternate_active || !app->history_count) ? 0 :
		 (int64_t)app->history_count * cell_h;
	cur_px = (int64_t)app->view_offset * cell_h + app->scroll_pixels;
	next_px = cur_px + pixels;
	if (next_px < 0)
		next_px = 0;
	if (next_px > max_px)
		next_px = max_px;
	if (next_px == cur_px) {
		app->velocity = 0;
		app->scroll_frac = 0;
		return 0;
	}
	target_offset = (size_t)(next_px / cell_h);
	target_sub = next_px % cell_h;
	if (target_offset != app->view_offset) {
		int64_t saved_frac = app->scroll_frac;
		int r = terminal_app_scroll(app,
					    (int64_t)target_offset - (int64_t)app->view_offset);
		if (r < 0)
			return r;
		if (app->view_offset != target_offset) {
			app->velocity = 0;
			app->scroll_pixels = 0;
			app->scroll_frac = 0;
			return 0;
		}
		app->scroll_frac = saved_frac;
	}
	app->scroll_pixels = target_sub;
	app->dirty = true;
	return 0;
}

int terminal_app_touch_tick(terminal_app *app, uint64_t now)
{
	if (app->touch_time && !app->touch_moved && !app->touch_multi &&
	    now - app->touch_time >= 500) {
		for (unsigned i = 0; i < 2; i++)
			if (app->touch[i].down)
				return terminal_touch_select(app, i);
	}
	if (!app->velocity || app->touch[0].down || app->touch[1].down)
		return 0;
	uint64_t elapsed = now > app->touch_tick ? now - app->touch_tick : 0;

	if (elapsed < 8)
		return 0;
	if (elapsed > 50)
		elapsed = 50;
	app->touch_tick = now;
	app->scroll_frac += app->velocity * (int64_t)elapsed;
	int64_t px = app->scroll_frac / 1000;

	app->scroll_frac -= px * 1000;
	int r = px ? terminal_touch_scroll(app, px) : 0;

	app->velocity = app->velocity * (int64_t)(1000 - elapsed * 5) / 1000;
	if (llabs(app->velocity) < 70) {
		app->velocity = 0;
		app->scroll_frac = 0;
	}
	return r;
}

int terminal_app_touch_event(terminal_app*app,const struct window_event*event){
	if(!app||!event){errno=EINVAL;return -1;}
	const struct window_event_input*input=&event->input;
	uint64_t now=terminal_now_ms();
	unsigned index=2,count=0;
	for(unsigned i=0;i<2;i++)if(app->touch[i].down){
		count++;
		if(app->touch[i].slot==input->slot)index=i;
	}
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		if(index<2||count==2)return 0;
		index=app->touch[0].down?1:0;
		app->touch[index].down=true,app->touch[index].slot=input->slot;
		app->touch[index].x=app->touch[index].start_x=input->local_x;
		app->touch[index].y=app->touch[index].start_y=input->local_y;
		app->velocity = 0;
		app->scroll_frac = 0;
		app->touch_tick = now;
		if (count) {
			app->touch_multi = true;
			app->touch_moved = true;
			app->tap_time = 0;
			terminal_app_selection_cancel(app);
			return 0;
		}
		app->touch_multi = false;
		app->touch_moved = false;
		app->touch_time=now;
		if(terminal_touch_handle(app,input->local_x,input->local_y)){
			app->selecting=app->touch_selecting=true,app->selection_slot=input->slot;
			app->touch_time=0,app->tap_time=0;
			return 0;
		}
		terminal_app_selection_cancel(app);
		if(app->tap_time&&now-app->tap_time<=350&&
			llabs(input->local_x-app->tap_x)<=app->cell_height&&
			llabs(input->local_y-app->tap_y)<=app->cell_height)
			return terminal_touch_select(app,index);
		return 0;
	}
	if(index==2)return 0;
	if(event->type==WINDOW_EVENT_TOUCH_MOTION){
		int64_t delta=input->local_y-app->touch[index].y;
		app->touch[index].x=input->local_x,app->touch[index].y=input->local_y;
		if(app->selecting)return terminal_app_selection_update(
			app,input->local_x,input->local_y,input->slot,true
		);
		if(!app->touch_moved&&
			llabs(input->local_x-app->touch[index].start_x)<8&&
			llabs(input->local_y-app->touch[index].start_y)<8)return 0;
		app->touch_moved=true,app->tap_time=0;
		if (count == 2)
			delta /= 2;
		uint64_t elapsed = now > app->touch_tick ? now - app->touch_tick : 0;

		if (elapsed < 8)
			elapsed = 8;
		if (elapsed > 64)
			elapsed = 64;
		if (delta) {
			int64_t sample = delta * 1000 / (int64_t)elapsed;

			if (sample > 12000)
				sample = 12000;
			if (sample < -12000)
				sample = -12000;
			if (app->velocity && ((app->velocity > 0) == (sample > 0)))
				app->velocity = (app->velocity * 3 + sample) / 4;
			else
				app->velocity = sample;
			app->touch_tick = now;
		}
		return terminal_touch_scroll(app, delta);
	}
	if (event->type == WINDOW_EVENT_TOUCH_UP ||
	    event->type == WINDOW_EVENT_TOUCH_CANCEL) {
		app->touch[index].down = false;
		app->touch_time = 0;
		if (event->type == WINDOW_EVENT_TOUCH_CANCEL) {
			app->velocity = 0;
			app->scroll_frac = 0;
			app->tap_time = 0;
			terminal_app_selection_cancel(app);
		}else if(app->selecting){
			app->selecting=false,app->touch_selecting=false,app->handle_anchor=false;
			return terminal_app_copy_selection(app);
		}else if(!app->touch_moved&&!app->touch_multi){
			app->tap_time=now,app->tap_x=input->local_x,app->tap_y=input->local_y;
		}
		if(now-app->touch_tick>100)app->velocity=0;
		app->touch_tick=now;
	}
	return 0;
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
