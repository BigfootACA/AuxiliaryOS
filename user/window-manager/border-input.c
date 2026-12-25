/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<aux-log.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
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
	wm_resize_preview_hide(state);
	state->border_drag=(wm_border_drag){0};
}

int wm_border_resize_begin(
	wm_state*state,wm_frame*frame,uint32_t region,uint32_t slot,
	int64_t pointer_x,int64_t pointer_y
){
	int saved;
	if(!state||!frame){errno=EINVAL;return -1;}
	if(state->border_drag.active)return 0;
	region&=wm_border_edges;
	if(!region||
		(region&WINDOW_INPUT_REGION_BORDER_LEFT&&region&WINDOW_INPUT_REGION_BORDER_RIGHT)||
		(region&WINDOW_INPUT_REGION_BORDER_TOP&&region&WINDOW_INPUT_REGION_BORDER_BOTTOM))
		return 0;
	if(!frame->alive||!frame->visible||frame->minimized||frame->maximized)return 0;
	state->border_drag=(wm_border_drag){
		.origin={
			.x=frame->client_x,
			.y=frame->client_y,
			.width=frame->client_width,
			.height=frame->client_height,
		},
		.client_id=frame->client_id,
		.region=region,
		.slot=slot,
		.pointer_x=pointer_x,
		.pointer_y=pointer_y,
		.current_x=pointer_x,
		.current_y=pointer_y,
		.active=true,
	};
	if(wm_manager_activate(state,frame->client_id,false)<0){
		saved=errno;
		wm_border_drag_reset(state);
		errno=saved;
		return -1;
	}
	if(wm_resize_preview_show(state,frame,&state->border_drag.origin)<0)
		wm_resize_preview_hide(state);
	if(wm_restack_frame(state,frame)<0){
		saved=errno;
		wm_border_drag_reset(state);
		errno=saved;
		return -1;
	}
	return 0;
}

int wm_border_resize_update(
	wm_state*state,uint32_t slot,int64_t pointer_x,int64_t pointer_y
){
	wm_border_drag*drag;
	wm_frame*frame;
	wm_frame_geometry target;
	int64_t delta_x,delta_y;
	if(!state){errno=EINVAL;return -1;}
	drag=&state->border_drag;
	if(!drag->active||drag->slot!=slot)return 0;
	frame=wm_border_find_client(state,drag->client_id);
	if(!frame||!frame->visible||frame->minimized||frame->maximized){
		wm_border_drag_reset(state);
		return 0;
	}
	drag->current_x=pointer_x;
	drag->current_y=pointer_y;
	delta_x=wm_border_pointer_delta(pointer_x,drag->pointer_x);
	delta_y=wm_border_pointer_delta(pointer_y,drag->pointer_y);
	if(wm_frame_resize_geometry(
		state,frame,&drag->origin,drag->region,delta_x,delta_y,&target
	)<0)return -1;
	if(wm_resize_preview_show(state,frame,&target)<0)
		wm_resize_preview_hide(state);
	return 0;
}

int wm_border_resize_end(wm_state*state,uint32_t slot){
	wm_border_drag drag;
	wm_frame*frame;
	int64_t delta_x,delta_y;
	if(!state){errno=EINVAL;return -1;}
	if(!state->border_drag.active||state->border_drag.slot!=slot)return 0;
	drag=state->border_drag;
	wm_border_drag_reset(state);
	frame=wm_border_find_client(state,drag.client_id);
	if(!frame||!frame->visible||frame->minimized||frame->maximized)return 0;
	delta_x=wm_border_pointer_delta(drag.current_x,drag.pointer_x);
	delta_y=wm_border_pointer_delta(drag.current_y,drag.pointer_y);
	return wm_frame_resize_border(
		state,frame,&drag.origin,drag.region,delta_x,delta_y
	);
}

void wm_border_resize_cancel(wm_state*state,uint32_t slot){
	if(state&&state->border_drag.active&&state->border_drag.slot==slot)
		wm_border_drag_reset(state);
}

static uint32_t wm_border_drag_region(
	const wm_frame*frame,const struct window_event*event
){
	uint32_t region;
	if(!frame||!event)return 0;
	region=event->input.region&wm_border_edges;
	if(event->input.local_x<(int64_t)WM_RESIZE_HIT_WIDTH)
		region|=WINDOW_INPUT_REGION_BORDER_LEFT;
	if(event->input.local_x>=(int64_t)frame->client_width-(int64_t)WM_RESIZE_HIT_WIDTH)
		region|=WINDOW_INPUT_REGION_BORDER_RIGHT;
	if(event->input.local_y<(int64_t)WM_RESIZE_HIT_WIDTH)
		region|=WINDOW_INPUT_REGION_BORDER_TOP;
	if(event->input.local_y>=(int64_t)frame->client_height-(int64_t)WM_RESIZE_HIT_WIDTH)
		region|=WINDOW_INPUT_REGION_BORDER_BOTTOM;
	return region;
}

static int wm_border_drag_start(
	wm_state*state,const struct window_event*event
){
	wm_frame*frame;
	uint32_t region;
	if(state->border_drag.active){
		if(event->type!=WINDOW_EVENT_POINTER_BUTTON||
			event->input.slot!=UINT32_MAX)return 0;
		wm_border_resize_cancel(state,state->border_drag.slot);
	}
	if(!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	frame=wm_border_find_client(state,event->window_id);
	if(!frame)return 0;
	region=wm_border_drag_region(frame,event);
	return wm_border_resize_begin(
		state,frame,region,event->input.slot,
		event->input.global_x,event->input.global_y
	);
}

static int wm_border_drag_update(
	wm_state*state,const struct window_event*event
){
	if(!state->border_drag.active||state->border_drag.slot!=event->input.slot)
		return 0;
	return wm_border_resize_update(
		state,event->input.slot,event->input.global_x,event->input.global_y
	);
}

int wm_handle_global_input(wm_state*state,const struct window_event*event){
	struct window_event pen;
	if(!state||!event){errno=EINVAL;return -1;}
	/* A pen works the frames as a finger does. */
	if(gui_window_event_stylus_input(
		event,WINDOW_EVENT_TOUCH_DOWN,WINDOW_EVENT_TOUCH_MOTION,
		WINDOW_EVENT_TOUCH_UP,WINDOW_EVENT_TOUCH_CANCEL,&pen
	))event=&pen;
	if(event->flags&WINDOW_EVENT_GESTURE_REPLAY)return 0;
	if(!(event->flags&WINDOW_EVENT_GLOBAL))return 0;
	/*
	 * The pointer and touches on a lock screen are not for what is behind it.
	 * A gesture is given back to it, and keys are only looked at for whether
	 * a modifier is held once it is gone.
	 */
	if((state->locked||state->output_locked)&&event->type!=WINDOW_EVENT_KEYBOARD_KEY&&
		event->type!=WINDOW_EVENT_GESTURE){
		state->tablet_split.dragging=false;
		if(state->border_drag.active)wm_border_resize_cancel(state,state->border_drag.slot);
		return 0;
	}
	if(state->kiosk.active&&event->window_id!=state->kiosk.window_id){
		if(event->type==WINDOW_EVENT_TOUCH_DOWN||
			event->type==WINDOW_EVENT_TOUCH_MOTION||
			event->type==WINDOW_EVENT_TOUCH_UP||
			event->type==WINDOW_EVENT_TOUCH_CANCEL)
			return 0;
	}
	if(state->modal_id&&event->type!=WINDOW_EVENT_KEYBOARD_KEY&&
		event->type!=WINDOW_EVENT_GESTURE)return 0;
	if(!state->kiosk.active&&wm_tablet_split_input(state,event))return 0;
	switch(event->type){
	case WINDOW_EVENT_GESTURE:
		if(state->mobile_layout&&state->prefs.nav==SHELL_PREFS_NAV_GESTURES)
			return wm_handle_gesture_notice(state,event);
		return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		return wm_handle_global_key(state,event);
	case WINDOW_EVENT_POINTER_AXIS:
		if(state->kiosk.active)return 0;
		return wm_watch_route_axis(state,event)<0?-1:0;
	case WINDOW_EVENT_POINTER_BUTTON:
		if(event->input.input_code!=BTN_LEFT)return 0;
		if(event->input.input_value==1)
			return state->kiosk.active?0:wm_border_drag_start(state,event);
		if(event->input.input_value==0){
			if(wm_border_resize_update(
				state,event->input.slot,event->input.global_x,event->input.global_y
			)<0)return -1;
			return wm_border_resize_end(state,event->input.slot);
		}
		return 0;
	case WINDOW_EVENT_POINTER_MOTION:
		wm_note_bottom_edge(state,event->input.global_y);
		return wm_border_drag_update(state,event);
	case WINDOW_EVENT_POINTER_CANCEL:
		wm_border_resize_cancel(state,event->input.slot);
		return 0;
	case WINDOW_EVENT_POINTER_LEAVE:
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(state->kiosk.active)return 0;
		return wm_border_drag_start(state,event);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(state->border_drag.active&&
			state->border_drag.slot!=event->input.slot)return 0;
		return wm_border_drag_update(state,event);
	case WINDOW_EVENT_TOUCH_UP:
		if(wm_border_resize_update(
			state,event->input.slot,event->input.global_x,event->input.global_y
		)<0)return -1;
		return wm_border_resize_end(state,event->input.slot);
	case WINDOW_EVENT_TOUCH_CANCEL:
		wm_border_resize_cancel(state,event->input.slot);
		return 0;
	default:return 0;
	}
}
