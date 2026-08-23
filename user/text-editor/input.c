/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>

static bool text_editor_input_type_is(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static uint32_t text_editor_line_height(const gui_font*font){
	uint32_t height=(uint32_t)font->glyph_height+font->line_gap;
	return height?:1;
}

static gui_text_editor_action text_editor_toolbar_action(
	int64_t x,int64_t y,uint32_t width
){
	static const uint32_t widths[]={44,44,44,62,44,44,44,62};
	static const gui_text_editor_action actions[]={
		GUI_TEXT_EDITOR_ACTION_NEW,GUI_TEXT_EDITOR_ACTION_OPEN,
		GUI_TEXT_EDITOR_ACTION_SAVE,GUI_TEXT_EDITOR_ACTION_SAVE_AS,
		GUI_TEXT_EDITOR_ACTION_UNDO,GUI_TEXT_EDITOR_ACTION_REDO,
		GUI_TEXT_EDITOR_ACTION_FIND,GUI_TEXT_EDITOR_ACTION_REPLACE,
	};
	int64_t left=8;
	if(x<0||y<4||y>=(int64_t)TEXT_EDITOR_TOOLBAR_HEIGHT-4||
		x>=(int64_t)width)return (gui_text_editor_action)-1;
	for(size_t index=0;index<sizeof(actions)/sizeof(actions[0]);index++){
		if(x>=left&&x<left+widths[index])return actions[index];
		left+=widths[index]+6;
		if(left>=(int64_t)width)break;
	}
	return (gui_text_editor_action)-1;
}

static int text_editor_pointer_offset(
	gui_text_editor*editor,int64_t x,int64_t y,
	uint32_t width,uint32_t height,const gui_font*font,size_t*offset
){
	uint32_t line_height=text_editor_line_height(font);
	int64_t body_top=TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT;
	uint64_t local_x,local_y,line,column;
	(void)width,(void)height;
	if(y<body_top)y=body_top;
	if(x<(int64_t)TEXT_EDITOR_GUTTER_WIDTH)x=TEXT_EDITOR_GUTTER_WIDTH;
	local_x=(uint64_t)(x-TEXT_EDITOR_GUTTER_WIDTH)+editor->scroll.offset_x;
	local_y=(uint64_t)(y-body_top)+editor->scroll.offset_y;
	if(local_x>TEXT_EDITOR_TEXT_PADDING)local_x-=TEXT_EDITOR_TEXT_PADDING;
	else local_x=0;
	if(local_y>TEXT_EDITOR_TEXT_PADDING)local_y-=TEXT_EDITOR_TEXT_PADDING;
	else local_y=0;
	line=local_y/line_height;
	column=font->advance?local_x/font->advance:0;
	if(line>SIZE_MAX||column>SIZE_MAX){errno=EOVERFLOW;return -1;}
	return gui_text_editor_offset_at(editor,(size_t)line,(size_t)column,offset);
}

static int text_editor_pointer_button(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font,bool pressed,bool touch
){
	gui_text_editor_action action;
	size_t offset;
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)return 0;
	if(!pressed){
		if(editor->pointer_toolbar){
			action=editor->pointer_action;
			editor->pointer_toolbar=false;
			editor->pointer_action=(gui_text_editor_action)-1;
			editor->pointer_down=false,editor->pointer_selecting=false;
			if(action!=(gui_text_editor_action)-1&&text_editor_toolbar_action(
				input->local_x,input->local_y,width
			)==action){
				int result=gui_text_editor_dispatch(editor,action,NULL);
				return result<0?1:result;
			}
		}
		editor->pointer_down=false,editor->pointer_selecting=false;
		return 0;
	}
	editor->pointer_down=true;
	action=text_editor_toolbar_action(input->local_x,input->local_y,width);
	if(action!=(gui_text_editor_action)-1){
		editor->pointer_toolbar=true,editor->pointer_action=action;
		return 0;
	}
	if(input->local_y<(int64_t)(TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT)||
		input->local_y>=(int64_t)height-TEXT_EDITOR_STATUS_HEIGHT){
		editor->pointer_down=false;
		return 0;
	}
	editor->pointer_toolbar=false,editor->pointer_selecting=true;
	if(text_editor_pointer_offset(
		editor,input->local_x,input->local_y,width,height,font,&offset
	)<0)return -1;
	return gui_text_editor_set_cursor(editor,offset,editor->shift_pressed);
}

static int text_editor_pointer_motion(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	size_t offset;
	if(!editor->pointer_selecting||editor->pointer_toolbar)return 0;
	if(text_editor_pointer_offset(
		editor,input->local_x,input->local_y,width,height,font,&offset
	)<0)return -1;
	return gui_text_editor_set_cursor(editor,offset,true);
}

static void text_editor_input_reset(gui_text_editor*editor){
	editor->shift_pressed=false,editor->control_pressed=false,editor->alt_pressed=false;
	editor->pointer_down=false,editor->pointer_toolbar=false;
	editor->pointer_selecting=false,editor->touch_active=false;
	editor->pointer_action=(gui_text_editor_action)-1;
}

static int text_editor_keyboard_event(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	char message[GUI_TEXT_EDITOR_STATUS_MAX];
	int result,saved;
	if(input->input_value<0||input->input_value>2){errno=EINVAL;return -1;}
	result=text_editor_handle_key(
		editor,input->input_code,input->input_value,width,height,font
	);
	if(result>=0)return result;
	saved=errno?:EIO;
	if(!editor->status_code){
		snprintf(message,sizeof(message),"Input failed (%d)",saved);
		text_editor_set_status(editor,message,saved);
	}
	errno=saved;
	return 1;
}

int gui_text_editor_handle_window_event(
	gui_text_editor*editor,const struct window_event*event,
	uint32_t width,uint32_t height,const gui_font*font
){
	const struct window_event_input*input;
	int64_t amount;
	if(!editor||!event||!font){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->flags&WINDOW_EVENT_OVERFLOW)text_editor_input_reset(editor);
	if(event->type>=WINDOW_EVENT_KEYBOARD_FOCUS_IN&&
		event->type<=WINDOW_EVENT_TOUCH_CANCEL&&
		!(event->flags&WINDOW_EVENT_HAS_TARGET))return 0;
	input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:return 1;
	case WINDOW_EVENT_DESTROYED:editor->quit_requested=true;return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:editor->focused=true;return 1;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		editor->focused=false,text_editor_input_reset(editor);
		return 1;
	case WINDOW_EVENT_KEYBOARD_RESET:text_editor_input_reset(editor);return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!editor->focused||!text_editor_input_type_is(input,EV_KEY))return 0;
		return text_editor_keyboard_event(editor,input,width,height,font);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(!text_editor_input_type_is(input,EV_KEY))return 0;
		return text_editor_pointer_button(
			editor,input,width,height,font,input->input_value!=0,false
		);
	case WINDOW_EVENT_POINTER_MOTION:
		return text_editor_pointer_motion(editor,input,width,height,font);
	case WINDOW_EVENT_POINTER_AXIS:
		if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)return 0;
		if(!text_editor_input_type_is(input,EV_REL)||!input->input_value)return 0;
		amount=input->input_value;
		if(input->input_code==REL_WHEEL_HI_RES||input->input_code==REL_HWHEEL_HI_RES)
			amount=amount/120?:amount>0?1:-1;
		amount=-amount*(int64_t)text_editor_line_height(font)*TEXT_EDITOR_SCROLL_LINES;
		if(input->input_code==REL_WHEEL||input->input_code==REL_WHEEL_HI_RES)
			return gui_text_editor_scroll(editor,0,amount);
		if(input->input_code==REL_HWHEEL||input->input_code==REL_HWHEEL_HI_RES)
			return gui_text_editor_scroll(editor,amount,0);
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:
		editor->pointer_down=false,editor->pointer_toolbar=false;
		editor->pointer_selecting=false;
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(editor->touch_active)return 0;
		editor->touch_active=true,editor->touch_slot=input->slot;
		return text_editor_pointer_button(editor,input,width,height,font,true,true);
	case WINDOW_EVENT_TOUCH_MOTION:
		if(!editor->touch_active||input->slot!=editor->touch_slot)return 0;
		return text_editor_pointer_motion(editor,input,width,height,font);
	case WINDOW_EVENT_TOUCH_UP:
		if(!editor->touch_active||input->slot!=editor->touch_slot)return 0;
		editor->touch_active=false;
		return text_editor_pointer_button(editor,input,width,height,font,false,true);
	case WINDOW_EVENT_TOUCH_CANCEL:
		editor->touch_active=false,editor->pointer_down=false;
		editor->pointer_toolbar=false,editor->pointer_selecting=false;
		return 0;
	default:return 0;
	}
}
