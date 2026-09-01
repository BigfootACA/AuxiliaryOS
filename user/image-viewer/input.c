/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

#define IMAGE_VIEWER_WHEEL_STEP_LIMIT 64U

static bool image_viewer_input_type_is(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static int image_viewer_input_result(const gui_image_viewer*viewer,int result){
	if(result>=0)return result;
	return viewer->status_code?1:-1;
}

static int image_viewer_wheel_zoom(
	gui_image_viewer*viewer,int steps,uint32_t width,uint32_t height
){
	uint64_t count=steps<0?(uint64_t)(-(int64_t)steps):(uint64_t)steps;
	gui_image_viewer_action action=steps>0?
		GUI_IMAGE_VIEWER_ACTION_ZOOM_IN:GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT;
	int changed=0;
	if(count>IMAGE_VIEWER_WHEEL_STEP_LIMIT)count=IMAGE_VIEWER_WHEEL_STEP_LIMIT;
	for(uint64_t index=0;index<count;index++){
		int result=gui_image_viewer_dispatch(viewer,action,width,height);
		if(result<0)return result;
		if(!result)break;
		changed=1;
	}
	return changed;
}

static uint64_t image_viewer_axis_distance(int64_t first,int64_t second){
	if(first>=second)return (uint64_t)first-(uint64_t)second;
	return (uint64_t)second-(uint64_t)first;
}

static int64_t image_viewer_input_delta(int64_t current,int64_t previous){
	if(previous>0&&current<INT64_MIN+previous)return INT64_MIN;
	if(previous<0&&current>INT64_MAX+previous)return INT64_MAX;
	return current-previous;
}

static void image_viewer_tap_reset(gui_image_viewer*viewer){
	viewer->last_tap_time=0;
	viewer->last_tap_x=0,viewer->last_tap_y=0;
	viewer->last_tap_touch=false;
}

static int image_viewer_content_tap(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height,bool touch
){
	uint64_t horizontal=image_viewer_axis_distance(
		input->local_x,viewer->pointer_start_x
	);
	uint64_t vertical=image_viewer_axis_distance(
		input->local_y,viewer->pointer_start_y
	);
	uint64_t timestamp=input->timestamp_ms;
	bool second;
	gui_image_viewer_action action;
	if(viewer->touch_multitouch||horizontal>IMAGE_VIEWER_TAP_DISTANCE||
		vertical>IMAGE_VIEWER_TAP_DISTANCE||!timestamp){
		image_viewer_tap_reset(viewer);
		return 0;
	}
	second=viewer->last_tap_time&&timestamp>=viewer->last_tap_time&&
		timestamp-viewer->last_tap_time<=IMAGE_VIEWER_DOUBLE_TAP_MS&&
		viewer->last_tap_touch==touch&&
		image_viewer_axis_distance(input->local_x,viewer->last_tap_x)<=
			IMAGE_VIEWER_TAP_DISTANCE&&
		image_viewer_axis_distance(input->local_y,viewer->last_tap_y)<=
			IMAGE_VIEWER_TAP_DISTANCE;
	if(!second){
		viewer->last_tap_time=timestamp;
		viewer->last_tap_x=input->local_x,viewer->last_tap_y=input->local_y;
		viewer->last_tap_touch=touch;
		return 0;
	}
	image_viewer_tap_reset(viewer);
	action=viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT?
		GUI_IMAGE_VIEWER_ACTION_ACTUAL:GUI_IMAGE_VIEWER_ACTION_FIT;
	return gui_image_viewer_dispatch(viewer,action,width,height);
}

static void image_viewer_touch_reset(gui_image_viewer*viewer){
	viewer->touch_active=false,viewer->touch_secondary_active=false;
	viewer->touch_pinching=false,viewer->touch_multitouch=false;
	viewer->touch_swipe_candidate=false,viewer->touch_pinch_distance=0;
	viewer->pointer_down=false,viewer->pointer_toolbar=false;
	viewer->pointer_panning=false,viewer->pointer_action=(gui_image_viewer_action)-1;
	viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
}

static int image_viewer_prompt_pointer(
	gui_image_viewer*viewer,const image_viewer_layout*layout,
	int64_t x,const gui_font*font
){
	gui_size prefix={0};
	uint64_t pixel,column;
	size_t offset=0,old_cursor=viewer->prompt.cursor,old_anchor=viewer->prompt.anchor;
	uint32_t shift=0;
	if(gui_font_measure(
		font,viewer->prompt.text,viewer->prompt.cursor,&prefix
	)<0)return -1;
	if(prefix.width+8>layout->dialog_field.width)
		shift=prefix.width+8-layout->dialog_field.width;
	if(x<=(int64_t)layout->dialog_field.x+4)pixel=0;
	else{
		uint64_t local=(uint64_t)(x-layout->dialog_field.x-4);
		pixel=local>UINT64_MAX-shift?UINT64_MAX:local+shift;
	}
	if(!font->advance)column=0;
	else if(pixel>UINT64_MAX-font->advance/2U)column=UINT64_MAX;
	else column=(pixel+font->advance/2U)/font->advance;
	while(offset<viewer->prompt.length&&column--){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			viewer->prompt.text+offset,viewer->prompt.length-offset,&used,&code
		)<0)return -1;
		offset+=used;
	}
	if(gui_text_edit_set_selection(&viewer->prompt,offset,offset)<0)return -1;
	return old_cursor!=viewer->prompt.cursor||old_anchor!=viewer->prompt.anchor;
}

static int image_viewer_dialog_activate(
	gui_image_viewer*viewer,image_viewer_pointer_target target,
	uint32_t width,uint32_t height
){
	switch(target){
	case IMAGE_VIEWER_POINTER_DIALOG_OPEN:return image_viewer_submit_open(viewer);
	case IMAGE_VIEWER_POINTER_DIALOG_CANCEL:return gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_CANCEL,width,height
	);
	case IMAGE_VIEWER_POINTER_NONE:
	case IMAGE_VIEWER_POINTER_DIALOG_FIELD:break;
	}
	errno=EINVAL;
	return -1;
}

static int image_viewer_dialog_pointer(
	gui_image_viewer*viewer,const struct window_event_input*input,
	const image_viewer_layout*layout,uint32_t width,uint32_t height,bool pressed
){
	image_viewer_pointer_target target=image_viewer_dialog_hit(
		layout,input->local_x,input->local_y
	);
	image_viewer_pointer_target recorded;
	if(!pressed){
		recorded=(image_viewer_pointer_target)viewer->pointer_target;
		viewer->pointer_down=false,viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
		if(target!=recorded||target==IMAGE_VIEWER_POINTER_NONE||
			target==IMAGE_VIEWER_POINTER_DIALOG_FIELD)return 0;
		return image_viewer_dialog_activate(viewer,target,width,height);
	}
	viewer->pointer_down=false,viewer->pointer_toolbar=false;
	viewer->pointer_panning=false,viewer->pointer_action=(gui_image_viewer_action)-1;
	viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
	if(target==IMAGE_VIEWER_POINTER_NONE)return 0;
	viewer->pointer_down=true,viewer->pointer_target=(uint32_t)target;
	if(target==IMAGE_VIEWER_POINTER_DIALOG_FIELD)return image_viewer_prompt_pointer(
		viewer,layout,input->local_x,gui_font_builtin()
	);
	return 0;
}

static int image_viewer_pointer_button(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height,bool pressed,bool touch
){
	image_viewer_layout layout;
	gui_image_viewer_action action;
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	if(image_viewer_layout_compute(&layout,width,height)<0)return -1;
	if(viewer->open_dialog)return image_viewer_dialog_pointer(
		viewer,input,&layout,width,height,pressed
	);
	if(!pressed){
		if(viewer->pointer_toolbar){
			action=viewer->pointer_action;
			viewer->pointer_toolbar=false;
			viewer->pointer_action=(gui_image_viewer_action)-1;
			viewer->pointer_down=false,viewer->pointer_panning=false;
			if(action!=(gui_image_viewer_action)-1&&image_viewer_layout_hit(
				&layout,input->local_x,input->local_y
			)==action)return gui_image_viewer_dispatch(viewer,action,width,height);
			return 0;
		}
		if(!viewer->pointer_panning){viewer->pointer_down=false;return 0;}
		viewer->pointer_down=false,viewer->pointer_panning=false;
		return image_viewer_content_tap(
			viewer,input,width,height,touch
		);
	}
	viewer->pointer_down=true;
	action=image_viewer_layout_hit(&layout,input->local_x,input->local_y);
	if(action!=(gui_image_viewer_action)-1){
		image_viewer_tap_reset(viewer);
		viewer->pointer_toolbar=true,viewer->pointer_action=action;
		return 0;
	}
	if(gui_rect_contains(
		&layout.content,(gui_point){
			input->local_x>INT32_MAX?INT32_MAX:input->local_x<INT32_MIN?INT32_MIN:(int32_t)input->local_x,
			input->local_y>INT32_MAX?INT32_MAX:input->local_y<INT32_MIN?INT32_MIN:(int32_t)input->local_y,
		}
	)){
		viewer->pointer_panning=true;
		viewer->pointer_start_x=input->local_x;
		viewer->pointer_start_y=input->local_y;
		viewer->drag_x=input->local_x,viewer->drag_y=input->local_y;
	}
	return 0;
}

static int image_viewer_pointer_motion(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int64_t dx,dy;
	if(viewer->open_dialog)return 0;
	if(!viewer->pointer_panning||viewer->pointer_toolbar)return 0;
	dx=image_viewer_input_delta(input->local_x,viewer->drag_x);
	dy=image_viewer_input_delta(input->local_y,viewer->drag_y);
	viewer->drag_x=input->local_x,viewer->drag_y=input->local_y;
	return gui_image_viewer_pan(viewer,dx,dy,width,height);
}

static uint32_t image_viewer_touch_distance(const gui_image_viewer*viewer){
	uint64_t horizontal=image_viewer_axis_distance(viewer->drag_x,viewer->touch_secondary_x);
	uint64_t vertical=image_viewer_axis_distance(viewer->drag_y,viewer->touch_secondary_y);
	if(horizontal>UINT32_MAX||vertical>UINT32_MAX-horizontal)return UINT32_MAX;
	return (uint32_t)(horizontal+vertical);
}

static int image_viewer_touch_zoom(
	gui_image_viewer*viewer,uint32_t width,uint32_t height
){
	uint32_t distance=image_viewer_touch_distance(viewer);
	uint64_t zoom;
	if(!viewer->touch_pinch_distance){
		if(distance)viewer->touch_pinch_distance=distance;
		return 0;
	}
	zoom=(uint64_t)viewer->touch_pinch_zoom_milli*distance/viewer->touch_pinch_distance;
	if(zoom>GUI_IMAGE_VIEWER_ZOOM_MAX)zoom=GUI_IMAGE_VIEWER_ZOOM_MAX;
	return gui_image_viewer_set_zoom(viewer,(uint32_t)zoom,width,height);
}

static int image_viewer_touch_second_down(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	image_viewer_layout layout;
	gui_point point;
	if(viewer->open_dialog)return 0;
	if(input->slot==viewer->touch_slot||viewer->touch_secondary_active||
		!viewer->pointer_panning||viewer->pointer_toolbar)return 0;
	image_viewer_tap_reset(viewer);
	if(image_viewer_layout_compute(&layout,width,height)<0)return -1;
	point=(gui_point){
		input->local_x>INT32_MAX?INT32_MAX:input->local_x<INT32_MIN?INT32_MIN:(int32_t)input->local_x,
		input->local_y>INT32_MAX?INT32_MAX:input->local_y<INT32_MIN?INT32_MIN:(int32_t)input->local_y,
	};
	if(!gui_rect_contains(&layout.content,point))return 0;
	viewer->touch_secondary_active=true,viewer->touch_secondary_slot=input->slot;
	viewer->touch_secondary_x=input->local_x,viewer->touch_secondary_y=input->local_y;
	viewer->touch_pinching=true,viewer->touch_multitouch=true;
	viewer->touch_swipe_candidate=false,viewer->pointer_panning=false;
	viewer->touch_pinch_distance=image_viewer_touch_distance(viewer);
	viewer->touch_pinch_zoom_milli=image_viewer_effective_zoom(
		viewer,layout.content.width,layout.content.height
	);
	return 0;
}

static int image_viewer_touch_down(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int result;
	if(viewer->touch_active)
		return image_viewer_touch_second_down(viewer,input,width,height);
	viewer->touch_active=true,viewer->touch_slot=input->slot;
	viewer->touch_start_x=input->local_x,viewer->touch_start_y=input->local_y;
	viewer->touch_secondary_active=false,viewer->touch_pinching=false;
	viewer->touch_multitouch=false,viewer->touch_pinch_distance=0;
	result=image_viewer_pointer_button(viewer,input,width,height,true,true);
	if(result<0){image_viewer_touch_reset(viewer);return -1;}
	viewer->touch_swipe_candidate=viewer->pointer_panning&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT;
	return result;
}

static int image_viewer_touch_motion(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	if(!viewer->touch_active)return 0;
	if(viewer->touch_secondary_active&&input->slot==viewer->touch_secondary_slot){
		viewer->touch_secondary_x=input->local_x,viewer->touch_secondary_y=input->local_y;
		return image_viewer_touch_zoom(viewer,width,height);
	}
	if(input->slot!=viewer->touch_slot)return 0;
	if(viewer->touch_secondary_active){
		viewer->drag_x=input->local_x,viewer->drag_y=input->local_y;
		return image_viewer_touch_zoom(viewer,width,height);
	}
	return image_viewer_pointer_motion(viewer,input,width,height);
}

static int image_viewer_touch_up(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	gui_image_viewer_action action;
	uint64_t horizontal,vertical;
	bool swipe;
	int result;
	if(!viewer->touch_active)return 0;
	if(viewer->touch_secondary_active){
		if(input->slot==viewer->touch_secondary_slot){
			viewer->touch_secondary_active=false,viewer->touch_pinching=false;
			viewer->touch_pinch_distance=0,viewer->pointer_panning=true;
			viewer->touch_start_x=viewer->drag_x,viewer->touch_start_y=viewer->drag_y;
			return 0;
		}
		if(input->slot!=viewer->touch_slot)return 0;
		viewer->touch_slot=viewer->touch_secondary_slot;
		viewer->drag_x=viewer->touch_secondary_x,viewer->drag_y=viewer->touch_secondary_y;
		viewer->touch_start_x=viewer->drag_x,viewer->touch_start_y=viewer->drag_y;
		viewer->touch_secondary_active=false,viewer->touch_pinching=false;
		viewer->touch_pinch_distance=0,viewer->pointer_panning=true;
		return 0;
	}
	if(input->slot!=viewer->touch_slot)return 0;
	horizontal=image_viewer_axis_distance(input->local_x,viewer->touch_start_x);
	vertical=image_viewer_axis_distance(input->local_y,viewer->touch_start_y);
	swipe=viewer->touch_swipe_candidate&&!viewer->touch_multitouch&&
		viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT&&horizontal>=IMAGE_VIEWER_SWIPE_MIN&&
		vertical<=horizontal/2U;
	action=input->local_x<viewer->touch_start_x?
		GUI_IMAGE_VIEWER_ACTION_NEXT:GUI_IMAGE_VIEWER_ACTION_PREVIOUS;
	result=image_viewer_pointer_button(viewer,input,width,height,false,true);
	image_viewer_touch_reset(viewer);
	if(result<0||!swipe)return result;
	return gui_image_viewer_dispatch(viewer,action,width,height);
}

static int image_viewer_touch_cancel(
	gui_image_viewer*viewer,const struct window_event_input*input
){
	if(!viewer->touch_active)return 0;
	if(input->slot!=viewer->touch_slot&&
		(!viewer->touch_secondary_active||input->slot!=viewer->touch_secondary_slot))return 0;
	image_viewer_touch_reset(viewer);
	image_viewer_tap_reset(viewer);
	return 0;
}

int gui_image_viewer_handle_window_event(
	gui_image_viewer*viewer,const struct window_event*event,
	uint32_t width,uint32_t height
){
	const struct window_event_input*input;
	int steps;
	if(!viewer||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		image_viewer_touch_reset(viewer);
		image_viewer_tap_reset(viewer);
		viewer->control_pressed=false,viewer->shift_pressed=false;
		viewer->alt_pressed=false;
		gui_scroll_axis_input_reset(&viewer->wheel_input);
	}
	if(event->type>=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&
		event->type<=WINDOW_EVENT_TOUCH_CANCEL&&
		!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:return 1;
	case WINDOW_EVENT_DESTROYED:viewer->quit_requested=true;return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:viewer->focused=true;return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		viewer->focused=false,viewer->control_pressed=false,viewer->shift_pressed=false;
		viewer->alt_pressed=false;
		gui_scroll_axis_input_reset(&viewer->wheel_input);
		image_viewer_touch_reset(viewer);
		image_viewer_tap_reset(viewer);
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:
		viewer->control_pressed=false,viewer->shift_pressed=false;
		viewer->alt_pressed=false;
		gui_scroll_axis_input_reset(&viewer->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!viewer->focused||!image_viewer_input_type_is(input,EV_KEY))return 0;
		return image_viewer_input_result(viewer,image_viewer_handle_key(
			viewer,input,width,height
		));
	case WINDOW_EVENT_POINTER_BUTTON:
		if(!image_viewer_input_type_is(input,EV_KEY))return 0;
		return image_viewer_input_result(viewer,image_viewer_pointer_button(
			viewer,input,width,height,input->input_value!=0,false
		));
	case WINDOW_EVENT_POINTER_MOTION:
		return image_viewer_pointer_motion(viewer,input,width,height);
	case WINDOW_EVENT_POINTER_AXIS:
		if(viewer->open_dialog){
			gui_scroll_axis_input_reset(&viewer->wheel_input);
			return 0;
		}
		if(!image_viewer_input_type_is(input,EV_REL)||!input->input_value)return 0;
		if(input->input_code!=REL_WHEEL&&input->input_code!=REL_WHEEL_HI_RES)return 0;
		image_viewer_tap_reset(viewer);
		steps=gui_scroll_axis_input_steps(
			&viewer->wheel_input,input->input_code,input->input_value
		);
		if(steps)
			return image_viewer_input_result(
				viewer,image_viewer_wheel_zoom(viewer,steps,width,height)
			);
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:
		viewer->pointer_down=false,viewer->pointer_toolbar=false;
		viewer->pointer_panning=false,viewer->pointer_action=(gui_image_viewer_action)-1;
		viewer->pointer_target=IMAGE_VIEWER_POINTER_NONE;
		gui_scroll_axis_input_reset(&viewer->wheel_input);
		image_viewer_tap_reset(viewer);
		return 0;
	case WINDOW_EVENT_POINTER_LEAVE:
		gui_scroll_axis_input_reset(&viewer->wheel_input);
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(!image_viewer_input_type_is(input,EV_ABS))return 0;
		return image_viewer_input_result(viewer,image_viewer_touch_down(
			viewer,input,width,height
		));
	case WINDOW_EVENT_TOUCH_MOTION:
		if(!image_viewer_input_type_is(input,EV_ABS))return 0;
		return image_viewer_input_result(viewer,image_viewer_touch_motion(
			viewer,input,width,height
		));
	case WINDOW_EVENT_TOUCH_UP:
		if(!image_viewer_input_type_is(input,EV_ABS))return 0;
		return image_viewer_input_result(viewer,image_viewer_touch_up(
			viewer,input,width,height
		));
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!image_viewer_input_type_is(input,EV_ABS))return 0;
		return image_viewer_touch_cancel(viewer,input);
	default:return 0;
	}
}
