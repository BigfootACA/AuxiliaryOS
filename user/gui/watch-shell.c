/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-shell.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<limits.h>

#define GUI_WATCH_DP_BASE 160U
#define GUI_WATCH_MAX_DP 320U
#define GUI_WATCH_MIN_DP 44U
#define GUI_WATCH_SHAPE_RATIO 5U
#define GUI_WATCH_SHAPE_RATIO_BASE 4U
#define GUI_WATCH_ROUND_SIDE_PER_MILLE 707U
#define GUI_WATCH_SQUARE_INSET_DIVISOR 12U

static bool gui_watch_shape_valid(gui_watch_shape shape){
	return shape==GUI_WATCH_SHAPE_SQUARE||shape==GUI_WATCH_SHAPE_ROUND;
}

static bool gui_watch_input_valid(gui_watch_input input){
	return input==GUI_WATCH_INPUT_TOUCH||input==GUI_WATCH_INPUT_BUTTONS;
}

static uint32_t gui_watch_dp(uint32_t pixels,uint32_t dpi){
	uint64_t value;
	if(!dpi)dpi=GUI_WATCH_DP_BASE;
	value=(uint64_t)pixels*GUI_WATCH_DP_BASE/dpi;
	return value>UINT32_MAX?UINT32_MAX:(uint32_t)value;
}

static uint32_t gui_watch_target(uint32_t dpi){
	uint64_t value=(uint64_t)GUI_WATCH_MIN_DP*(dpi?:GUI_WATCH_DP_BASE);
	value=(value+GUI_WATCH_DP_BASE-1U)/GUI_WATCH_DP_BASE;
	return value>UINT32_MAX?UINT32_MAX:(uint32_t)value;
}

bool gui_watch_display_is_small(const gui_watch_display*display){
	uint32_t width_dp,height_dp,short_dp,long_dp;
	if(!display||!display->width||!display->height||
		!gui_watch_shape_valid(display->shape)||
		!gui_watch_input_valid(display->input))return false;
	width_dp=gui_watch_dp(display->width,display->dpi);
	height_dp=gui_watch_dp(display->height,display->dpi);
	short_dp=width_dp<height_dp?width_dp:height_dp;
	long_dp=width_dp>height_dp?width_dp:height_dp;
	return short_dp>=GUI_WATCH_MIN_DP&&long_dp<=GUI_WATCH_MAX_DP&&
		(uint64_t)long_dp*GUI_WATCH_SHAPE_RATIO_BASE<=
		(uint64_t)short_dp*GUI_WATCH_SHAPE_RATIO;
}

int gui_watch_layout_make(
	const gui_watch_display*display,const gui_rect*output,
	gui_watch_layout*layout
){
	uint32_t dpi,target,short_side,inset,side;
	if(!display||!output||!layout||!output->width||!output->height||
		!gui_watch_shape_valid(display->shape)||
		!gui_watch_input_valid(display->input)){
		errno=EINVAL;
		return -1;
	}
	if(!gui_watch_display_is_small(display)){
		errno=ENOSPC;
		return -1;
	}
	dpi=display->dpi?:GUI_WATCH_DP_BASE;
	target=gui_watch_target(dpi);
	short_side=output->width<output->height?output->width:output->height;
	if(display->shape==GUI_WATCH_SHAPE_ROUND){
		side=(uint32_t)(((uint64_t)short_side*
			GUI_WATCH_ROUND_SIDE_PER_MILLE)/1000U);
		if(side<target){errno=ENOSPC;return -1;}
		if(side>output->width||side>output->height){errno=EOVERFLOW;return -1;}
		*layout=(gui_watch_layout){
			.content={
				.x=output->x+(int32_t)((output->width-side)/2U),
				.y=output->y+(int32_t)((output->height-side)/2U),
				.width=side,.height=side,
			},
			.dpi=dpi,.minimum_target=target,
			.max_visible_apps=4,.max_task_stack=2,
			.round_clip=true,
			.touch_first=display->input==GUI_WATCH_INPUT_TOUCH,
			.button_navigation=display->input==GUI_WATCH_INPUT_BUTTONS,
		};
		return 0;
	}
	inset=short_side/GUI_WATCH_SQUARE_INSET_DIVISOR;
	if(inset<target/2U)inset=target/2U;
	if((uint64_t)inset*2U>=output->width||
		(uint64_t)inset*2U>=output->height){errno=ENOSPC;return -1;}
	*layout=(gui_watch_layout){
		.content={
			.x=output->x+(int32_t)inset,
			.y=output->y+(int32_t)inset,
			.width=output->width-inset*2U,
			.height=output->height-inset*2U,
		},
		.dpi=dpi,.minimum_target=target,
		.max_visible_apps=4,.max_task_stack=2,
		.round_clip=false,
		.touch_first=display->input==GUI_WATCH_INPUT_TOUCH,
		.button_navigation=display->input==GUI_WATCH_INPUT_BUTTONS,
	};
	return 0;
}

const char*gui_watch_shape_name(gui_watch_shape shape){
	switch(shape){
	case GUI_WATCH_SHAPE_SQUARE:return "square";
	case GUI_WATCH_SHAPE_ROUND:return "round";
	default:return "unknown";
	}
}

const char*gui_watch_input_name(gui_watch_input input){
	switch(input){
	case GUI_WATCH_INPUT_TOUCH:return "touch";
	case GUI_WATCH_INPUT_BUTTONS:return "buttons";
	default:return "unknown";
	}
}

int gui_watch_focus_action_for_key(
	gui_watch_input input,uint16_t code,int32_t value,
	gui_watch_focus_action*action
){
	if(!action||!gui_watch_input_valid(input)){errno=EINVAL;return -1;}
	*action=GUI_WATCH_FOCUS_NONE;
	if(!value)return 0;
	if(input!=GUI_WATCH_INPUT_BUTTONS){errno=ENOTSUP;return -1;}
	switch(code){
	case KEY_UP:case KEY_LEFT:case BTN_DPAD_UP:case BTN_DPAD_LEFT:
		*action=GUI_WATCH_FOCUS_PREVIOUS;return 0;
	case KEY_DOWN:case KEY_RIGHT:case BTN_DPAD_DOWN:case BTN_DPAD_RIGHT:
		*action=GUI_WATCH_FOCUS_NEXT;return 0;
	case KEY_ENTER:case KEY_KPENTER:case BTN_SOUTH:
		*action=GUI_WATCH_FOCUS_ACTIVATE;return 0;
	case KEY_BACK:case KEY_ESC:case KEY_BACKSPACE:
		*action=GUI_WATCH_FOCUS_BACK;return 0;
	default:errno=ENOTSUP;return -1;
	}
}
