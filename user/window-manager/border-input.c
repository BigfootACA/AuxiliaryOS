/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static const uint32_t wm_border_edges=
	WINDOW_INPUT_REGION_BORDER_LEFT|WINDOW_INPUT_REGION_BORDER_RIGHT|
	WINDOW_INPUT_REGION_BORDER_TOP|WINDOW_INPUT_REGION_BORDER_BOTTOM;

static wm_frame*wm_border_find_client(wm_state*state,uint32_t client_id){
	for(size_t index=0;index<state->frame_count;index++)
		if(state->frames[index]&&state->frames[index]->alive&&
			state->frames[index]->client_id==client_id)return state->frames[index];
	return NULL;
}

static int64_t wm_border_pointer_delta(int64_t current,int64_t start){
	if(start<0&&current>INT64_MAX+start)return INT64_MAX;
	if(start>0&&current<INT64_MIN+start)return INT64_MIN;
	return current-start;
}

static void wm_border_drag_reset(wm_state*state){
	state->border_drag=(wm_border_drag){0};
}

static int wm_border_drag_start(
	wm_state*state,const struct window_event*event
){
	wm_frame*frame;
	uint32_t region;
	if(state->border_drag.active||
		!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	region=event->input.region&wm_border_edges;
	if(!region||
		(region&WINDOW_INPUT_REGION_BORDER_LEFT&&region&WINDOW_INPUT_REGION_BORDER_RIGHT)||
		(region&WINDOW_INPUT_REGION_BORDER_TOP&&region&WINDOW_INPUT_REGION_BORDER_BOTTOM))
		return 0;
	frame=wm_border_find_client(state,event->window_id);
	if(!frame||!frame->visible||frame->minimized||frame->maximized)return 0;
	if(wm_manager_activate(state,frame->client_id,false)<0)return -1;
	if(wm_restack_frame(state,frame)<0)return -1;
	state->border_drag=(wm_border_drag){
		.origin={
			.x=frame->client_x,
			.y=frame->client_y,
			.width=frame->client_width,
			.height=frame->client_height,
		},
		.client_id=frame->client_id,
		.region=region,
		.slot=event->input.slot,
		.pointer_x=event->input.global_x,
		.pointer_y=event->input.global_y,
		.active=true,
	};
	return 0;
}

static int wm_border_drag_update(
	wm_state*state,const struct window_event*event
){
	wm_border_drag*drag=&state->border_drag;
	wm_frame*frame;
	int64_t delta_x,delta_y;
	if(!drag->active||!(event->flags&WINDOW_EVENT_HAS_TARGET)||
		event->window_id!=drag->client_id)return 0;
	frame=wm_border_find_client(state,drag->client_id);
	if(!frame||!frame->visible||frame->minimized||frame->maximized){
		wm_border_drag_reset(state);
		return 0;
	}
	delta_x=wm_border_pointer_delta(event->input.global_x,drag->pointer_x);
	delta_y=wm_border_pointer_delta(event->input.global_y,drag->pointer_y);
	return wm_frame_resize_border(
		state,frame,&drag->origin,drag->region,delta_x,delta_y
	);
}

int wm_handle_global_input(wm_state*state,const struct window_event*event){
	if(!state||!event){errno=EINVAL;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW)wm_border_drag_reset(state);
	if(!(event->flags&WINDOW_EVENT_GLOBAL))return 0;
	switch(event->type){
	case WINDOW_EVENT_POINTER_BUTTON:
		if(event->input.input_code!=BTN_LEFT)return 0;
		if(event->input.input_value==1)return wm_border_drag_start(state,event);
		if(event->input.input_value==0)wm_border_drag_reset(state);
		return 0;
	case WINDOW_EVENT_POINTER_MOTION:
		return wm_border_drag_update(state,event);
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_POINTER_LEAVE:
		wm_border_drag_reset(state);
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		return wm_border_drag_start(state,event);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(state->border_drag.active&&
			state->border_drag.slot!=event->input.slot)return 0;
		return wm_border_drag_update(state,event);
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(state->border_drag.active&&
			state->border_drag.slot==event->input.slot)wm_border_drag_reset(state);
		return 0;
	default:return 0;
	}
}
