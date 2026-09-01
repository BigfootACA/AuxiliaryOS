/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/scroll.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static uint64_t gui_scroll_limit(uint64_t content,uint64_t viewport){
	return content>viewport?content-viewport:0;
}

static uint64_t gui_scroll_clamp(uint64_t value,uint64_t maximum){
	return value>maximum?maximum:value;
}

static uint64_t gui_scroll_add(uint64_t value,int64_t delta,uint64_t maximum){
	if(value>maximum)value=maximum;
	if(delta<0){
		uint64_t amount=(uint64_t)(-(delta+1))+1;
		return amount>value?0:value-amount;
	}
	if((uint64_t)delta>maximum-value)return maximum;
	return value+(uint64_t)delta;
}

static uint64_t gui_scroll_end(uint64_t start,uint64_t length){
	return length>UINT64_MAX-start?UINT64_MAX:start+length;
}

static uint64_t gui_scroll_ratio(uint64_t value,uint64_t scale,uint64_t maximum){
	if(!maximum)return 0;
	return (uint64_t)(((uint128_t)value*scale)/maximum);
}

void gui_scroll_init(gui_scroll_view*view){
	if(view)*view=(gui_scroll_view){0};
}

int gui_scroll_set_extents(
	gui_scroll_view*view,uint64_t content_width,uint64_t content_height,
	uint64_t viewport_width,uint64_t viewport_height
){
	if(!view){errno=EINVAL;return -1;}
	view->content_width=content_width,view->content_height=content_height;
	view->viewport_width=viewport_width,view->viewport_height=viewport_height;
	view->offset_x=gui_scroll_clamp(view->offset_x,gui_scroll_limit(content_width,viewport_width));
	view->offset_y=gui_scroll_clamp(view->offset_y,gui_scroll_limit(content_height,viewport_height));
	return 0;
}

int gui_scroll_to(gui_scroll_view*view,uint64_t x,uint64_t y){
	if(!view){errno=EINVAL;return -1;}
	view->offset_x=gui_scroll_clamp(x,gui_scroll_limit(view->content_width,view->viewport_width));
	view->offset_y=gui_scroll_clamp(y,gui_scroll_limit(view->content_height,view->viewport_height));
	return 0;
}

int gui_scroll_by(gui_scroll_view*view,int64_t x,int64_t y){
	if(!view){errno=EINVAL;return -1;}
	view->offset_x=gui_scroll_add(view->offset_x,x,gui_scroll_limit(view->content_width,view->viewport_width));
	view->offset_y=gui_scroll_add(view->offset_y,y,gui_scroll_limit(view->content_height,view->viewport_height));
	return 0;
}

static uint64_t gui_scroll_reveal_axis(
	uint64_t offset,uint64_t viewport,uint64_t start,uint64_t length,uint64_t maximum
){
	uint64_t end=gui_scroll_end(start,length),visible_end=gui_scroll_end(offset,viewport);
	if(start<offset)return gui_scroll_clamp(start,maximum);
	if(end<=visible_end)return offset;
	if(length>=viewport)return gui_scroll_clamp(start,maximum);
	return gui_scroll_clamp(end-viewport,maximum);
}

int gui_scroll_reveal(gui_scroll_view*view,const gui_scroll_rect*rect){
	if(!view||!rect){errno=EINVAL;return -1;}
	view->offset_x=gui_scroll_reveal_axis(
		view->offset_x,view->viewport_width,rect->x,rect->width,
		gui_scroll_limit(view->content_width,view->viewport_width)
	);
	view->offset_y=gui_scroll_reveal_axis(
		view->offset_y,view->viewport_height,rect->y,rect->height,
		gui_scroll_limit(view->content_height,view->viewport_height)
	);
	return 0;
}

uint64_t gui_scroll_max_offset(const gui_scroll_view*view,gui_scroll_axis axis){
	if(!view||axis>GUI_SCROLL_VERTICAL)return 0;
	if(axis==GUI_SCROLL_HORIZONTAL)
		return gui_scroll_limit(view->content_width,view->viewport_width);
	return gui_scroll_limit(view->content_height,view->viewport_height);
}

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

int gui_scrollbar_thumb(
	const gui_scroll_view*view,gui_scroll_axis axis,
	const gui_rect*track,uint32_t minimum,gui_rect*thumb
){
	uint64_t content,viewport,offset,maximum;
	uint32_t track_length,length,travel,position;
	if(!view||!track||!thumb||axis>GUI_SCROLL_VERTICAL){errno=EINVAL;return -1;}
	track_length=axis==GUI_SCROLL_HORIZONTAL?track->width:track->height;
	content=axis==GUI_SCROLL_HORIZONTAL?view->content_width:view->content_height;
	viewport=axis==GUI_SCROLL_HORIZONTAL?view->viewport_width:view->viewport_height;
	offset=axis==GUI_SCROLL_HORIZONTAL?view->offset_x:view->offset_y;
	if(!track_length){*thumb=(gui_rect){track->x,track->y,0,0};return 0;}
	if(!content||content<=viewport)length=track_length;
	else{
		length=(uint32_t)gui_scroll_ratio(viewport,track_length,content);
		if(length<minimum)length=minimum;
		if(length>track_length)length=track_length;
	}
	travel=track_length-length;
	maximum=gui_scroll_max_offset(view,axis);
	if(offset>maximum)offset=maximum;
	position=(uint32_t)gui_scroll_ratio(offset,travel,maximum);
	if(axis==GUI_SCROLL_HORIZONTAL){
		if((int64_t)track->x+position>INT32_MAX){errno=EOVERFLOW;return -1;}
		*thumb=(gui_rect){track->x+(int32_t)position,track->y,length,track->height};
	}else{
		if((int64_t)track->y+position>INT32_MAX){errno=EOVERFLOW;return -1;}
		*thumb=(gui_rect){track->x,track->y+(int32_t)position,track->width,length};
	}
	return 0;
}

int gui_scrollbar_drag(
	gui_scroll_view*view,gui_scroll_axis axis,const gui_rect*track,
	uint32_t thumb_length,int32_t pointer,int32_t grab_offset
){
	uint64_t maximum,offset;
	uint32_t track_length,travel,position;
	int64_t coordinate,start;
	if(!view||!track||axis>GUI_SCROLL_VERTICAL){errno=EINVAL;return -1;}
	track_length=axis==GUI_SCROLL_HORIZONTAL?track->width:track->height;
	start=axis==GUI_SCROLL_HORIZONTAL?track->x:track->y;
	if(thumb_length>track_length)thumb_length=track_length;
	travel=track_length-thumb_length;
	coordinate=(int64_t)pointer-grab_offset-start;
	if(coordinate<0)position=0;
	else if((uint64_t)coordinate>travel)position=travel;
	else position=(uint32_t)coordinate;
	maximum=gui_scroll_max_offset(view,axis);
	offset=gui_scroll_ratio(position,maximum,travel);
	if(axis==GUI_SCROLL_HORIZONTAL)view->offset_x=offset;
	else view->offset_y=offset;
	return 0;
}

void gui_scrollbar_state_init(gui_scrollbar_state*state){
	if(state)*state=(gui_scrollbar_state){.minimum_thumb=8};
}

static int32_t gui_scrollbar_coordinate(gui_scroll_axis axis,gui_point point){
	return axis==GUI_SCROLL_HORIZONTAL?point.x:point.y;
}

static int gui_scrollbar_begin_drag(
	gui_scroll_view*view,gui_scrollbar_state*state,gui_scroll_axis axis,
	const gui_rect*track,const gui_rect*thumb,gui_point point
){
	int32_t coordinate=gui_scrollbar_coordinate(axis,point);
	int64_t start=axis==GUI_SCROLL_HORIZONTAL?thumb->x:thumb->y;
	int64_t grab=(int64_t)coordinate-start;
	if(!gui_rect_contains(thumb,point))grab=state->thumb_length/2;
	if(grab<0)grab=0;
	if(grab>INT32_MAX){errno=EOVERFLOW;return -1;}
	state->grab_offset=(int32_t)grab,state->dragging=true,state->hovered=true;
	return gui_scrollbar_drag(
		view,axis,track,state->thumb_length,coordinate,state->grab_offset
	);
}

static int gui_scrollbar_continue_drag(
	gui_scroll_view*view,const gui_scrollbar_state*state,
	gui_scroll_axis axis,const gui_rect*track,gui_point point
){
	return gui_scrollbar_drag(
		view,axis,track,state->thumb_length,
		gui_scrollbar_coordinate(axis,point),state->grab_offset
	);
}

int gui_scrollbar_handle_event(
	gui_scroll_view*view,gui_scrollbar_state*state,gui_scroll_axis axis,
	const gui_rect*track,const gui_input_event*event
){
	gui_rect thumb;
	uint64_t old_x,old_y;
	bool old_hovered,old_dragging,old_touch;
	uint32_t track_length,minimum;
	int64_t delta;
	if(!view||!state||!track||!event||axis>GUI_SCROLL_VERTICAL){errno=EINVAL;return -1;}
	track_length=axis==GUI_SCROLL_HORIZONTAL?track->width:track->height;
	if(track_length>INT32_MAX){errno=EOVERFLOW;return -1;}
	minimum=state->minimum_thumb?:8;
	if(gui_scrollbar_thumb(view,axis,track,minimum,&thumb)<0)return -1;
	state->thumb_length=axis==GUI_SCROLL_HORIZONTAL?thumb.width:thumb.height;
	old_x=view->offset_x,old_y=view->offset_y;
	old_hovered=state->hovered,old_dragging=state->dragging,old_touch=state->touch_active;
	switch(event->type){
	case GUI_INPUT_POINTER_MOVE:
		state->hovered=gui_rect_contains(&thumb,event->position);
		if(state->dragging&&gui_scrollbar_continue_drag(view,state,axis,track,event->position)<0)return -1;
		break;
	case GUI_INPUT_POINTER_DOWN:
		if(!event->primary||!gui_rect_contains(track,event->position))break;
		if(gui_scrollbar_begin_drag(view,state,axis,track,&thumb,event->position)<0)return -1;
		break;
	case GUI_INPUT_POINTER_UP:
		if(!event->primary||!state->dragging)break;
		if(gui_scrollbar_continue_drag(view,state,axis,track,event->position)<0)return -1;
		if(gui_scrollbar_thumb(view,axis,track,minimum,&thumb)<0)return -1;
		state->dragging=false,state->hovered=gui_rect_contains(&thumb,event->position);
		break;
	case GUI_INPUT_TOUCH_DOWN:
		if(state->touch_active||!gui_rect_contains(track,event->position))break;
		state->touch_active=true,state->touch_slot=event->touch_slot;
		if(gui_scrollbar_begin_drag(view,state,axis,track,&thumb,event->position)<0){
			state->touch_active=false;
			return -1;
		}
		break;
	case GUI_INPUT_TOUCH_MOVE:
		if(!state->touch_active||event->touch_slot!=state->touch_slot)break;
		if(gui_scrollbar_continue_drag(view,state,axis,track,event->position)<0)return -1;
		break;
	case GUI_INPUT_TOUCH_UP:
		if(!state->touch_active||event->touch_slot!=state->touch_slot)break;
		if(gui_scrollbar_continue_drag(view,state,axis,track,event->position)<0)return -1;
		state->touch_active=false,state->dragging=false,state->hovered=false;
		break;
	case GUI_INPUT_TOUCH_CANCEL:
		if(!state->touch_active||event->touch_slot!=state->touch_slot)break;
		state->touch_active=false,state->dragging=false,state->hovered=false;
		break;
	case GUI_INPUT_SCROLL:
		delta=axis==GUI_SCROLL_HORIZONTAL?(event->delta_x?:event->delta_y):event->delta_y;
		if(axis==GUI_SCROLL_HORIZONTAL){
			if(gui_scroll_by(view,delta,0)<0)return -1;
		}else if(gui_scroll_by(view,0,delta)<0)return -1;
		break;
	case GUI_INPUT_KEY:return 0;
	default:errno=EINVAL;return -1;
	}
	return old_x!=view->offset_x||old_y!=view->offset_y||old_hovered!=state->hovered||
		old_dragging!=state->dragging||old_touch!=state->touch_active;
}

int gui_scrollbar_draw(
	gui_canvas*canvas,const gui_scroll_view*view,gui_scroll_axis axis,
	const gui_rect*track,const gui_theme*theme,const gui_scrollbar_state*state
){
	gui_rect saved,clip,thumb;
	gui_color thumb_color;
	uint32_t minimum=state&&state->minimum_thumb?state->minimum_thumb:8;
	if(!gui_canvas_valid(canvas)||!view||!track||!theme||axis>GUI_SCROLL_VERTICAL){
		errno=EINVAL;
		return -1;
	}
	if(gui_scrollbar_thumb(view,axis,track,minimum,&thumb)<0)return -1;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,track,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,track,theme->surface_alt)<0){
		gui_canvas_set_clip(canvas,&saved);
		return -1;
	}
	thumb_color=state&&state->dragging?theme->accent:
		(state&&state->hovered?theme->focus:theme->border);
	if(gui_canvas_fill_rect(canvas,&thumb,thumb_color)<0){
		gui_canvas_set_clip(canvas,&saved);
		return -1;
	}
	if(gui_canvas_set_clip(canvas,&saved)<0)return -1;
	return 0;
}

int gui_scroll_view_draw(
	gui_canvas*canvas,const gui_scroll_view*view,const gui_rect*viewport,
	gui_scroll_draw_fn draw,void*opaque
){
	gui_rect saved,clip;
	int result;
	if(!gui_canvas_valid(canvas)||!view||!viewport||!draw){errno=EINVAL;return -1;}
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,viewport,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	result=draw(canvas,viewport,view->offset_x,view->offset_y,opaque);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
