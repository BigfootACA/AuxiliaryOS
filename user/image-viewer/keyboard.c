/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

int image_viewer_handle_key(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height,int32_t pan_step
){
	bool pressed=input->input_value!=0;
	if(input->input_value<0||input->input_value>2){errno=EINVAL;return -1;}
	switch(input->input_code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:viewer->shift_pressed=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:viewer->control_pressed=pressed;return 0;
	case KEY_LEFTALT:case KEY_RIGHTALT:viewer->alt_pressed=pressed;return 0;
	default:break;
	}
	/* The open dialog's field types for itself. */
	if(viewer->open_dialog||!pressed)return 0;
	if(viewer->control_pressed&&input->input_code==KEY_O)
		return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,width,height);
	switch(input->input_code){
	case KEY_ESC:case KEY_Q:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_QUIT,width,height);
	case KEY_LEFT:
		return viewer->control_pressed?gui_image_viewer_pan(viewer,pan_step,0,width,height):
			gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_PREVIOUS,width,height);
	case KEY_RIGHT:
		return viewer->control_pressed?gui_image_viewer_pan(viewer,-pan_step,0,width,height):
			gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,width,height);
	case KEY_N:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,width,height);
	case KEY_P:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_PREVIOUS,width,height);
	case KEY_HOME:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_FIRST,width,height);
	case KEY_END:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_LAST,width,height);
	case KEY_EQUAL:case KEY_KPPLUS:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,width,height);
	case KEY_MINUS:case KEY_KPMINUS:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,width,height);
	case KEY_0:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_FIT,width,height);
	case KEY_1:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ACTUAL,width,height);
	case KEY_R:return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,width,height);
	case KEY_UP:return gui_image_viewer_pan(viewer,0,pan_step,width,height);
	case KEY_DOWN:return gui_image_viewer_pan(viewer,0,-pan_step,width,height);
	default:return 0;
	}
}
