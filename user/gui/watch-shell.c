/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-shell.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<limits.h>

#define GUI_WATCH_DP_BASE 160U
#define GUI_WATCH_MAX_DP 320U
#define GUI_WATCH_MIN_DP 44U
#define GUI_WATCH_MIN_CELL_DP 24U
#define GUI_WATCH_SHAPE_RATIO 5U
#define GUI_WATCH_SHAPE_RATIO_BASE 4U
#define GUI_WATCH_ROUND_SIDE_PER_MILLE 707U
#define GUI_WATCH_SQUARE_INSET_DIVISOR 12U

static bool gui_watch_shape_valid(gui_watch_shape shape){
	return shape==GUI_WATCH_SHAPE_SQUARE||shape==GUI_WATCH_SHAPE_ROUND;
}

static bool gui_watch_input_valid(gui_watch_input input){
	return input==GUI_WATCH_INPUT_TOUCH||input==GUI_WATCH_INPUT_BUTTONS||
		input==GUI_WATCH_INPUT_MIXED;
}

static bool gui_watch_buttons(gui_watch_input input){
	return input==GUI_WATCH_INPUT_BUTTONS||input==GUI_WATCH_INPUT_MIXED;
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

static uint32_t gui_watch_dp_target(uint32_t dp,uint32_t dpi){
	uint64_t value=(uint64_t)dp*(dpi?:GUI_WATCH_DP_BASE);
	value=(value+GUI_WATCH_DP_BASE-1U)/GUI_WATCH_DP_BASE;
	return value>UINT32_MAX?UINT32_MAX:(uint32_t)value;
}

static uint32_t gui_watch_cell_target(uint32_t dpi){
	return gui_watch_dp_target(GUI_WATCH_MIN_CELL_DP,dpi);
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
	uint32_t dpi,target,cell_target,short_side,inset,side;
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
	cell_target=gui_watch_cell_target(dpi);
	short_side=output->width<output->height?output->width:output->height;
	if(display->shape==GUI_WATCH_SHAPE_ROUND){
		side=(uint32_t)(((uint64_t)short_side*
			GUI_WATCH_ROUND_SIDE_PER_MILLE)/1000U);
		/* Leave one pixel beyond the minimum target for the circular edge. */
		if(side<target+1U){errno=ENOSPC;return -1;}
		if(side>output->width||side>output->height){errno=EOVERFLOW;return -1;}
		*layout=(gui_watch_layout){
			.content={
				.x=output->x+(int32_t)((output->width-side)/2U),
				.y=output->y+(int32_t)((output->height-side)/2U),
				.width=side,.height=side,
			},
			.dpi=dpi,.minimum_target=target,.minimum_cell=cell_target,
			.max_visible_apps=4,.max_task_stack=2,
			.round_clip=true,
			.touch_first=!gui_watch_buttons(display->input),
			.button_navigation=gui_watch_buttons(display->input),
		};
		if(gui_watch_grid_cells(layout,layout->content.width,
			layout->content.height,gui_watch_dp_target(6U,dpi),
			gui_watch_dp_target(4U,dpi),&side,&target)<0)return -1;
		return 0;
	}
	inset=short_side/GUI_WATCH_SQUARE_INSET_DIVISOR;
	if(inset<target/2U)inset=target/2U;
	if((uint64_t)inset*2U>=output->width||
		(uint64_t)inset*2U>=output->height||
		output->width-inset*2U<target||output->height-inset*2U<target){
		errno=ENOSPC;
		return -1;
	}
	*layout=(gui_watch_layout){
		.content={
			.x=output->x+(int32_t)inset,
			.y=output->y+(int32_t)inset,
			.width=output->width-inset*2U,
			.height=output->height-inset*2U,
		},
			.dpi=dpi,.minimum_target=target,.minimum_cell=cell_target,
		.max_visible_apps=4,.max_task_stack=2,
		.round_clip=false,
		.touch_first=!gui_watch_buttons(display->input),
		.button_navigation=gui_watch_buttons(display->input),
	};
	if(gui_watch_grid_cells(layout,layout->content.width,
		layout->content.height,gui_watch_dp_target(6U,dpi),
		gui_watch_dp_target(4U,dpi),&side,&target)<0)return -1;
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
	case GUI_WATCH_INPUT_MIXED:return "mixed";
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
	if(!gui_watch_buttons(input)){errno=ENOTSUP;return -1;}
	switch(code){
	case KEY_UP:case KEY_LEFT:case BTN_DPAD_UP:case BTN_DPAD_LEFT:
		*action=GUI_WATCH_FOCUS_PREVIOUS;return 0;
	case KEY_DOWN:case KEY_RIGHT:case BTN_DPAD_DOWN:case BTN_DPAD_RIGHT:
		*action=GUI_WATCH_FOCUS_NEXT;return 0;
	case KEY_ENTER:case KEY_KPENTER:case BTN_SOUTH:
		*action=GUI_WATCH_FOCUS_ACTIVATE;return 0;
	case KEY_BACK:case KEY_ESC:case KEY_BACKSPACE:case BTN_BACK:case BTN_SIDE:
		*action=GUI_WATCH_FOCUS_BACK;return 0;
	case KEY_HOME:case KEY_HOMEPAGE:
		*action=GUI_WATCH_FOCUS_HOME;return 0;
	case KEY_MENU:
		*action=GUI_WATCH_FOCUS_TASKS;return 0;
	default:errno=ENOTSUP;return -1;
	}
}

int gui_watch_focus_action_for_axis(
	gui_watch_input input,uint16_t code,int32_t value,
	gui_watch_focus_action*action
){
	if(!action||!gui_watch_input_valid(input)){errno=EINVAL;return -1;}
	*action=GUI_WATCH_FOCUS_NONE;
	if(!value)return 0;
	if(!gui_watch_buttons(input)){errno=ENOTSUP;return -1;}
	if(code==REL_DIAL||code==REL_WHEEL||code==REL_WHEEL_HI_RES||
		code==REL_HWHEEL||code==REL_HWHEEL_HI_RES){
		*action=value<0?GUI_WATCH_FOCUS_PREVIOUS:GUI_WATCH_FOCUS_NEXT;
		return 0;
	}
	errno=ENOTSUP;
	return -1;
}

int gui_watch_focus_action_for_gesture(
	gui_watch_input input,int32_t dx,int32_t dy,bool released,
	gui_watch_focus_action*action
){
	if(!action||!gui_watch_input_valid(input)){errno=EINVAL;return -1;}
	*action=GUI_WATCH_FOCUS_NONE;
	if(!released||(input!=GUI_WATCH_INPUT_TOUCH&&input!=GUI_WATCH_INPUT_MIXED)){
		errno=ENOTSUP;return -1;
	}
	if((dx>0?dx:-dx)<(dy>0?dy:-dy)){
		if(dy<0)*action=GUI_WATCH_FOCUS_HOME;
		else *action=GUI_WATCH_FOCUS_TASKS;
		return 0;
	}
	if(dx<0||dx>0){*action=GUI_WATCH_FOCUS_BACK;return 0;}
	errno=ENOTSUP;
	return -1;
}

bool gui_watch_rect_contains(const gui_rect*outer,const gui_rect*inner){
	if(!outer||!inner||inner->x<outer->x||inner->y<outer->y)return false;
	if(inner->width>outer->width||inner->height>outer->height)return false;
	return (uint64_t)(inner->x-outer->x)+inner->width<=outer->width&&
		(uint64_t)(inner->y-outer->y)+inner->height<=outer->height;
}

int gui_watch_grid_cells(
	const gui_watch_layout*layout,uint32_t workspace_width,
	uint32_t workspace_height,uint32_t padding,uint32_t gap,
	uint32_t*cell_width,uint32_t*cell_height
){
	uint64_t available_width,available_height;
	if(!layout||!cell_width||!cell_height||workspace_width<=padding*2U||
		workspace_height<=padding*2U||workspace_width<=gap||workspace_height<=gap){
		errno=EINVAL;
		return -1;
	}
	available_width=workspace_width-padding*2U-gap;
	available_height=workspace_height-padding*2U-gap;
	*cell_width=(uint32_t)(available_width/2U);
	*cell_height=(uint32_t)(available_height/2U);
	if(*cell_width<(layout->minimum_cell?:layout->minimum_target)||
		*cell_height<(layout->minimum_cell?:layout->minimum_target)){
		errno=ENOSPC;
		return -1;
	}
	return 0;
}

int gui_watch_policy_prepare(
	const gui_watch_display*display,const gui_rect*output,
	uint64_t generation,gui_watch_policy*policy
){
	if(!display||!output||!policy){errno=EINVAL;return -1;}
	*policy=(gui_watch_policy){0};
	if(gui_watch_layout_make(display,output,&policy->layout)<0)return -1;
	policy->output=*output;
	policy->generation=generation;
	policy->valid=true;
	return 0;
}

bool gui_watch_fullscreen_allowed(
	const gui_watch_policy*policy,bool system_surface
){
	if(!policy||!policy->valid)return false;
	return system_surface;
}

int gui_watch_transaction_prepare(
	const gui_watch_policy*before,const gui_watch_display*display,
	const gui_rect*output,uint64_t generation,gui_watch_transaction*transaction
){
	if(!before||!display||!output||!transaction){errno=EINVAL;return -1;}
	*transaction=(gui_watch_transaction){.before=*before,.step=GUI_WATCH_TXN_VALIDATE};
	if(gui_watch_policy_prepare(display,output,generation,&transaction->candidate)<0)
		return -1;
	transaction->step=GUI_WATCH_TXN_STAGE;
	return 0;
}

int gui_watch_transaction_step(
	gui_watch_transaction*transaction,gui_watch_txn_step step,bool success
){
	if(!transaction){errno=EINVAL;return -1;}
	if(!success){
		if(transaction->step==GUI_WATCH_TXN_ROLLED_BACK||
			transaction->step==GUI_WATCH_TXN_COMMITTED){errno=ESTALE;return -1;}
		transaction->candidate=transaction->before;
		transaction->step=GUI_WATCH_TXN_ROLLED_BACK;
		transaction->committed=false;
		errno=EIO;
		return -1;
	}
	if(transaction->step>=GUI_WATCH_TXN_COMMITTED||
		step!=transaction->step+1||step>GUI_WATCH_TXN_PERSIST){
		errno=EINVAL;
		return -1;
	}
	transaction->step=step;
	if(step==GUI_WATCH_TXN_PERSIST){
		transaction->step=GUI_WATCH_TXN_COMMITTED;
		transaction->committed=true;
	}
	return 0;
}

int gui_watch_power_transition(
	const gui_watch_power*before,gui_watch_power_state target,
	bool output_available,gui_watch_power*after
){
	if(!before||!after||target>GUI_WATCH_POWER_LOW){errno=EINVAL;return -1;}
	if(!output_available){errno=ENODEV;return -1;}
	*after=*before;
	after->state=target;
	switch(target){
	case GUI_WATCH_POWER_NORMAL:after->refresh_hz=60;after->animations=true;after->gpu=true;break;
	case GUI_WATCH_POWER_AMBIENT:after->refresh_hz=1;after->animations=false;after->gpu=false;break;
	case GUI_WATCH_POWER_LOW:after->refresh_hz=0;after->animations=false;after->gpu=false;break;
	}
	return 0;
}
