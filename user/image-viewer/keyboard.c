/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>

static bool image_viewer_letter(uint16_t code,char*letter){
	static const char upper_row[]="qwertyuiop";
	static const char middle_row[]="asdfghjkl";
	static const char lower_row[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper_row[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle_row[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower_row[code-KEY_Z];return true;}
	return false;
}

static bool image_viewer_printable_key(
	const gui_image_viewer*viewer,uint16_t code,char*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	char letter;
	if(image_viewer_letter(code,&letter)){
		if(viewer->shift_pressed!=viewer->caps_lock)letter=(char)(letter-'a'+'A');
		*value=letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		size_t index=code==KEY_0?9:code-KEY_1;
		*value=viewer->shift_pressed?shifted_digits[index]:digits[index];
		return true;
	}
	switch(code){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=viewer->shift_pressed?'_':'-';return true;
	case KEY_EQUAL:*value=viewer->shift_pressed?'+':'=';return true;
	case KEY_LEFTBRACE:*value=viewer->shift_pressed?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=viewer->shift_pressed?'}':']';return true;
	case KEY_BACKSLASH:*value=viewer->shift_pressed?'|':'\\';return true;
	case KEY_SEMICOLON:*value=viewer->shift_pressed?':':';';return true;
	case KEY_APOSTROPHE:*value=viewer->shift_pressed?'"':'\'';return true;
	case KEY_GRAVE:*value=viewer->shift_pressed?'~':'`';return true;
	case KEY_COMMA:*value=viewer->shift_pressed?'<':',';return true;
	case KEY_DOT:*value=viewer->shift_pressed?'>':'.';return true;
	case KEY_SLASH:*value=viewer->shift_pressed?'?':'/';return true;
	case KEY_KP0:*value='0';return true;
	case KEY_KP1:*value='1';return true;
	case KEY_KP2:*value='2';return true;
	case KEY_KP3:*value='3';return true;
	case KEY_KP4:*value='4';return true;
	case KEY_KP5:*value='5';return true;
	case KEY_KP6:*value='6';return true;
	case KEY_KP7:*value='7';return true;
	case KEY_KP8:*value='8';return true;
	case KEY_KP9:*value='9';return true;
	case KEY_KPDOT:*value='.';return true;
	case KEY_KPPLUS:*value='+';return true;
	case KEY_KPMINUS:*value='-';return true;
	case KEY_KPASTERISK:*value='*';return true;
	case KEY_KPSLASH:*value='/';return true;
	default:return false;
	}
}

static int image_viewer_prompt_key(
	gui_image_viewer*viewer,uint16_t code,bool pressed
){
	char printable;
	if(!pressed)return 0;
	if(code==KEY_ESC)return gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_CANCEL,0,0
	);
	if(code==KEY_ENTER||code==KEY_KPENTER)return image_viewer_submit_open(viewer);
	if(viewer->control_pressed&&code==KEY_A)return gui_text_edit_apply_command(
		&viewer->prompt,GUI_TEXT_COMMAND_SELECT_ALL
	);
	switch(code){
	case KEY_LEFT:return gui_text_edit_move_cursor(
		&viewer->prompt,viewer->control_pressed?GUI_TEXT_MOVE_PREVIOUS_WORD:
		GUI_TEXT_MOVE_PREVIOUS,viewer->shift_pressed
	);
	case KEY_RIGHT:return gui_text_edit_move_cursor(
		&viewer->prompt,viewer->control_pressed?GUI_TEXT_MOVE_NEXT_WORD:
		GUI_TEXT_MOVE_NEXT,viewer->shift_pressed
	);
	case KEY_HOME:return gui_text_edit_move_cursor(
		&viewer->prompt,GUI_TEXT_MOVE_DOCUMENT_START,viewer->shift_pressed
	);
	case KEY_END:return gui_text_edit_move_cursor(
		&viewer->prompt,GUI_TEXT_MOVE_DOCUMENT_END,viewer->shift_pressed
	);
	case KEY_BACKSPACE:return gui_text_edit_apply_command(
		&viewer->prompt,GUI_TEXT_COMMAND_BACKSPACE
	);
	case KEY_DELETE:return gui_text_edit_apply_command(
		&viewer->prompt,GUI_TEXT_COMMAND_DELETE
	);
	default:break;
	}
	if(viewer->control_pressed||viewer->alt_pressed||
		!image_viewer_printable_key(viewer,code,&printable))return 0;
	return gui_text_edit_insert(&viewer->prompt,&printable,1);
}

int image_viewer_handle_key(
	gui_image_viewer*viewer,const struct window_event_input*input,
	uint32_t width,uint32_t height
){
	bool pressed=input->input_value!=0;
	int result;
	if(input->input_value<0||input->input_value>2){errno=EINVAL;return -1;}
	/* The seat keeps Caps Lock for every window. */
	viewer->caps_lock=!!(input->locks&WINDOW_LOCK_CAPS);
	if(pressed){
		viewer->last_tap_time=0;
		viewer->last_tap_x=0,viewer->last_tap_y=0;
		viewer->last_tap_touch=false;
	}
	switch(input->input_code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:viewer->shift_pressed=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:viewer->control_pressed=pressed;return 0;
	case KEY_LEFTALT:case KEY_RIGHTALT:viewer->alt_pressed=pressed;return 0;
	case KEY_CAPSLOCK:return 0;
	default:break;
	}
	if(viewer->open_dialog){
		result=image_viewer_prompt_key(viewer,input->input_code,pressed);
		if(result<0&&!viewer->status_code)
			image_viewer_set_operation_error(viewer,"Edit path",errno?:EIO);
		return result;
	}
	if(viewer->control_pressed&&input->input_code==KEY_O&&pressed)
		return gui_image_viewer_dispatch(viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,width,height);
	switch(input->input_code){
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
