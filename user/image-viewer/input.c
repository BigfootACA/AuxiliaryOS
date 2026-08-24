/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static bool image_viewer_input_type_is(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static int image_viewer_input_result(const gui_image_viewer*viewer,int result){
	if(result>=0)return result;
	return viewer->status_code?1:-1;
}

static int image_viewer_key(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	bool pressed=input->input_value!=0;
	if(input->input_value<0||input->input_value>2){errno=EINVAL;return -1;}
	switch(input->input_code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:viewer->shift_pressed=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:viewer->control_pressed=pressed;return 0;
	case KEY_ESC:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_QUIT,width,height);return 0;
	case KEY_Q:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_QUIT,width,height);return 0;
	case KEY_LEFT:
		if(!pressed)return 0;
		return viewer->control_pressed?gui_image_viewer_pan(
			viewer,IMAGE_VIEWER_PAN_STEP,0,width,height
		):gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_PREVIOUS,width,height);
	case KEY_RIGHT:
		if(!pressed)return 0;
		return viewer->control_pressed?gui_image_viewer_pan(
			viewer,-IMAGE_VIEWER_PAN_STEP,0,width,height
		):gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,width,height);
	case KEY_N:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,width,height);return 0;
	case KEY_P:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_PREVIOUS,width,height);return 0;
	case KEY_HOME:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_FIRST,width,height);return 0;
	case KEY_END:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_LAST,width,height);return 0;
	case KEY_EQUAL:case KEY_KPPLUS:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,width,height);return 0;
	case KEY_MINUS:case KEY_KPMINUS:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,width,height);return 0;
	case KEY_0:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_FIT,width,height);return 0;
	case KEY_1:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ACTUAL,width,height);return 0;
	case KEY_R:if(pressed)return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,width,height);return 0;
	case KEY_UP:return pressed?gui_image_viewer_pan(viewer,0,IMAGE_VIEWER_PAN_STEP,width,height):0;
	case KEY_DOWN:return pressed?gui_image_viewer_pan(viewer,0,-IMAGE_VIEWER_PAN_STEP,width,height):0;
	default:return 0;
	}
}

static int image_viewer_pointer_button(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height,bool pressed,bool touch
){
	image_viewer_layout layout;
	gui_image_viewer_action action;
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	if(image_viewer_layout_compute(&layout,width,height)<0)return -1;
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
		viewer->pointer_down=false,viewer->pointer_panning=false;
		return 0;
	}
	viewer->pointer_down=true;
	action=image_viewer_layout_hit(&layout,input->local_x,input->local_y);
	if(action!=(gui_image_viewer_action)-1){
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
		viewer->drag_x=input->local_x,viewer->drag_y=input->local_y;
	}
	return 0;
}

static int image_viewer_pointer_motion(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	int64_t dx,dy;
	if(!viewer->pointer_panning||viewer->pointer_toolbar)return 0;
	dx=input->local_x-viewer->drag_x,dy=input->local_y-viewer->drag_y;
	viewer->drag_x=input->local_x,viewer->drag_y=input->local_y;
	return gui_image_viewer_pan(viewer,dx,dy,width,height);
}

int gui_image_viewer_handle_window_event(
	gui_image_viewer*viewer,const struct window_event*event,
	uint32_t width,uint32_t height
){
	const struct window_event_input*input;
	int64_t amount;
	if(!viewer||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		viewer->pointer_down=false,viewer->pointer_toolbar=false;
		viewer->pointer_panning=false,viewer->touch_active=false;
		viewer->control_pressed=false,viewer->shift_pressed=false;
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
		viewer->pointer_down=false,viewer->pointer_toolbar=false,viewer->pointer_panning=false;
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:
		viewer->control_pressed=false,viewer->shift_pressed=false;return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!viewer->focused||!image_viewer_input_type_is(input,EV_KEY))return 0;
		return image_viewer_input_result(viewer,image_viewer_key(viewer,input,width,height));
	case WINDOW_EVENT_POINTER_BUTTON:
		if(!image_viewer_input_type_is(input,EV_KEY))return 0;
		return image_viewer_input_result(viewer,image_viewer_pointer_button(
			viewer,input,width,height,input->input_value!=0,false
		));
	case WINDOW_EVENT_POINTER_MOTION:
		return image_viewer_pointer_motion(viewer,input,width,height);
	case WINDOW_EVENT_POINTER_AXIS:
		if(!image_viewer_input_type_is(input,EV_REL)||!input->input_value)return 0;
		amount=input->input_value;
		if(input->input_code==REL_WHEEL_HI_RES)amount=amount/120?:amount>0?1:-1;
		if(input->input_code==REL_WHEEL||input->input_code==REL_WHEEL_HI_RES)
			return image_viewer_input_result(viewer,gui_image_viewer_dispatch(viewer,
				amount>0?GUI_IMAGE_VIEWER_ACTION_ZOOM_IN:GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,
				width,height));
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:
		viewer->pointer_down=false,viewer->pointer_toolbar=false;
		viewer->pointer_panning=false,viewer->pointer_action=(gui_image_viewer_action)-1;
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(viewer->touch_active)return 0;
		viewer->touch_active=true,viewer->touch_slot=input->slot;
		return image_viewer_input_result(viewer,
			image_viewer_pointer_button(viewer,input,width,height,true,true));
	case WINDOW_EVENT_TOUCH_MOTION:
		if(!viewer->touch_active||input->slot!=viewer->touch_slot)return 0;
		return image_viewer_pointer_motion(viewer,input,width,height);
	case WINDOW_EVENT_TOUCH_UP:
		if(!viewer->touch_active||input->slot!=viewer->touch_slot)return 0;
		viewer->touch_active=false;
		return image_viewer_input_result(viewer,
			image_viewer_pointer_button(viewer,input,width,height,false,true));
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!viewer->touch_active||input->slot!=viewer->touch_slot)return 0;
		viewer->touch_active=false,viewer->pointer_down=false;
		viewer->pointer_toolbar=false,viewer->pointer_panning=false;
		return 0;
	default:return 0;
	}
}
