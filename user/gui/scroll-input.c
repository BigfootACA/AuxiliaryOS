/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/scroll.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static int64_t gui_scroll_axis_add(int64_t current,int32_t value){
	if(value>0&&current>INT64_MAX-value)return INT64_MAX;
	if(value<0&&current<INT64_MIN-value)return INT64_MIN;
	return current+value;
}

static int gui_scroll_axis_result(int64_t value){
	if(value>INT_MAX)return INT_MAX;
	if(value<INT_MIN)return INT_MIN;
	return (int)value;
}

void gui_scroll_axis_input_reset(gui_scroll_axis_input*input){
	if(input)*input=(gui_scroll_axis_input){0};
}

int gui_scroll_axis_input_steps(
	gui_scroll_axis_input*input,uint16_t code,int32_t value
){
	int64_t*remainder,total,steps;
	bool high_resolution;
	if(!input||!value)return 0;
	switch(code){
	case REL_WHEEL:
		remainder=&input->vertical_remainder,high_resolution=false;
		break;
	case REL_WHEEL_HI_RES:
		remainder=&input->vertical_remainder,high_resolution=true;
		break;
	case REL_HWHEEL:
		remainder=&input->horizontal_remainder,high_resolution=false;
		break;
	case REL_HWHEEL_HI_RES:
		remainder=&input->horizontal_remainder,high_resolution=true;
		break;
	default:return 0;
	}
	if(!high_resolution){
		*remainder=0;
		return value;
	}
	total=gui_scroll_axis_add(*remainder,value);
	steps=total/GUI_SCROLL_WHEEL_HI_RES_UNITS;
	*remainder=total%GUI_SCROLL_WHEEL_HI_RES_UNITS;
	return gui_scroll_axis_result(steps);
}
