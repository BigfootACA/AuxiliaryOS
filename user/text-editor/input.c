/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdint.h>

static bool text_editor_input_type_is(
	const struct window_event_input*input,uint16_t expected
){
	return input->input_type==0||input->input_type==expected;
}

static uint32_t text_editor_line_height(const gui_font*font){
	uint32_t height=(uint32_t)font->glyph_height+font->line_gap;
	return height?:1;
}

static uint64_t text_editor_axis_distance(int64_t first,int64_t second){
	if(first>=second)return (uint64_t)first-(uint64_t)second;
	return (uint64_t)second-(uint64_t)first;
}

static int64_t text_editor_subtract_saturated(int64_t first,int64_t second){
	if(second>0&&first<INT64_MIN+second)return INT64_MIN;
	if(second<0&&first>INT64_MAX+second)return INT64_MAX;
	return first-second;
}

static int32_t text_editor_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static int text_editor_pointer_offset(
	gui_text_editor*editor,const text_editor_layout*layout,
	int64_t x,int64_t y,const gui_font*font,size_t*offset
){
	uint32_t line_height=text_editor_line_height(font);
	uint64_t local_x,local_y,line,column;
	int64_t text_left=(int64_t)layout->body.x+TEXT_EDITOR_GUTTER_WIDTH;
	if(y<layout->body.y)y=layout->body.y;
	if(x<text_left)x=text_left;
	local_x=(uint64_t)(x-text_left)+editor->scroll.offset_x;
	local_y=(uint64_t)(y-layout->body.y)+editor->scroll.offset_y;
	if(local_x>TEXT_EDITOR_TEXT_PADDING)local_x-=TEXT_EDITOR_TEXT_PADDING;
	else local_x=0;
	if(local_y>TEXT_EDITOR_TEXT_PADDING)local_y-=TEXT_EDITOR_TEXT_PADDING;
	else local_y=0;
	line=local_y/line_height;
	column=font->advance?local_x/font->advance:0;
	if(line>SIZE_MAX||column>SIZE_MAX){errno=EOVERFLOW;return -1;}
	return gui_text_editor_offset_at(editor,(size_t)line,(size_t)column,offset);
}

static int text_editor_prompt_pointer(
	gui_text_editor*editor,const text_editor_layout*layout,
	int64_t x,const gui_font*font
){
	uint64_t pixel,column;
	size_t offset,end,columns,old_cursor=editor->prompt.cursor,old_anchor=editor->prompt.anchor;
	uint32_t inner_width=layout->dialog_field.width>8U?layout->dialog_field.width-8U:1U;
	columns=font->advance?inner_width/font->advance:1U;
	text_editor_prompt_view(editor,columns,&offset,&end,NULL);
	if(x<=(int64_t)layout->dialog_field.x+4)pixel=0;
	else pixel=(uint64_t)(x-layout->dialog_field.x-4);
	if(!font->advance)column=0;
	else if(pixel>UINT64_MAX-font->advance/2U)column=UINT64_MAX;
	else column=(pixel+font->advance/2U)/font->advance;
	while(offset<end&&column--){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			editor->prompt.text+offset,editor->prompt.length-offset,&used,&code
		)<0)return -1;
		offset+=used;
	}
	if(gui_text_edit_set_selection(&editor->prompt,offset,offset)<0)return -1;
	return old_cursor!=editor->prompt.cursor||old_anchor!=editor->prompt.anchor;
}

static int text_editor_input_layout(
	const gui_text_editor*editor,uint32_t width,uint32_t height,
	const gui_font*font,text_editor_layout*layout
){
	gui_rect frame={0,0,width,height};
	return text_editor_layout_build(editor,&frame,font,layout);
}

static int text_editor_context_menu_pointer(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font,bool pressed
){
	text_editor_layout layout;
	text_editor_pointer_target target,pressed_target;
	size_t index;
	int result;
	if(text_editor_input_layout(editor,width,height,font,&layout)<0)return -1;
	target=text_editor_layout_hit(
		editor,&layout,input->local_x,input->local_y
	);
	if(pressed){
		editor->pointer_down=false,editor->pointer_toolbar=false;
		editor->pointer_selecting=false;
		editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
		if(target<TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE){
			text_editor_context_menu_close(editor);
			return 1;
		}
		index=(size_t)(target-TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE);
		if(!text_editor_context_menu_control_enabled(editor,index))return 1;
		editor->context_menu_focus=index;
		editor->pointer_down=true,editor->pointer_target=(uint32_t)target;
		return 1;
	}
	pressed_target=(text_editor_pointer_target)editor->pointer_target;
	editor->pointer_down=false;
	editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
	if(target!=pressed_target||target<TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE)
		return 1;
	result=text_editor_activate_control(editor,target);
	return result<0&&editor->status_code?1:result;
}

static int text_editor_context_menu_pointer_open(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	text_editor_layout layout;
	text_editor_pointer_target target;
	size_t offset,start,end;
	text_editor_context_menu_close(editor);
	editor->pointer_down=false,editor->pointer_toolbar=false;
	editor->pointer_selecting=false;
	editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
	editor->pointer_action=(gui_text_editor_action)-1;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)return 0;
	if(text_editor_input_layout(editor,width,height,font,&layout)<0)return -1;
	target=text_editor_layout_hit(
		editor,&layout,input->local_x,input->local_y
	);
	if(target!=TEXT_EDITOR_POINTER_DOCUMENT)return 1;
	if(text_editor_pointer_offset(
		editor,&layout,input->local_x,input->local_y,font,&offset
	)<0||gui_text_edit_selection(&editor->document,&start,&end)<0)return -1;
	if(start==end||offset<start||offset>end)
		if(gui_text_editor_set_cursor(editor,offset,false)<0)return -1;
	text_editor_context_menu_open(
		editor,text_editor_coordinate(input->local_x),
		text_editor_coordinate(input->local_y),SIZE_MAX
	);
	return 1;
}

static int text_editor_pointer_button(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font,bool pressed,bool touch
){
	text_editor_layout layout;
	text_editor_pointer_target target,pressed_target;
	gui_text_editor_action action=(gui_text_editor_action)-1;
	size_t offset;
	int result;
	if(!touch&&input->input_code==BTN_RIGHT)
		return pressed?text_editor_context_menu_pointer_open(
			editor,input,width,height,font
		):0;
	if(!touch&&input->input_code!=BTN_LEFT)return 0;
	if(!touch&&editor->context_menu_visible)
		return text_editor_context_menu_pointer(
			editor,input,width,height,font,pressed
		);
	if(text_editor_input_layout(editor,width,height,font,&layout)<0)return -1;
	target=text_editor_layout_hit(
		editor,&layout,input->local_x,input->local_y
	);
	if(!pressed){
		pressed_target=(text_editor_pointer_target)editor->pointer_target;
		editor->pointer_down=false,editor->pointer_toolbar=false;
		editor->pointer_selecting=false;
		editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
		editor->pointer_action=(gui_text_editor_action)-1;
		if(target!=pressed_target||target==TEXT_EDITOR_POINTER_NONE)return 0;
		if(target==TEXT_EDITOR_POINTER_DOCUMENT){
			if(!touch)return 0;
			if(text_editor_pointer_offset(
				editor,&layout,input->local_x,input->local_y,font,&offset
			)<0)return -1;
			return gui_text_editor_set_cursor(editor,offset,false);
		}
		if(target==TEXT_EDITOR_POINTER_PROMPT_FIELD)return 0;
		result=text_editor_activate_control(editor,target);
		return result<0&&editor->status_code?1:result;
	}
	editor->pointer_down=false,editor->pointer_toolbar=false;
	editor->pointer_selecting=false;
	editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
	editor->pointer_action=(gui_text_editor_action)-1;
	if(target==TEXT_EDITOR_POINTER_NONE)return 0;
	if(target>=TEXT_EDITOR_POINTER_TOOLBAR_BASE){
		size_t index=(size_t)(target-TEXT_EDITOR_POINTER_TOOLBAR_BASE);
		if(!text_editor_toolbar_control_enabled(editor,index))return 0;
		action=text_editor_toolbar_control_action(index);
	}
	editor->pointer_down=true,editor->pointer_target=(uint32_t)target;
	if(target>=TEXT_EDITOR_POINTER_TOOLBAR_BASE){
		editor->pointer_toolbar=true,editor->pointer_action=action;
		return 0;
	}
	if(target==TEXT_EDITOR_POINTER_PROMPT_FIELD)
		return text_editor_prompt_pointer(editor,&layout,input->local_x,font);
	if(target!=TEXT_EDITOR_POINTER_DOCUMENT)return 0;
	editor->pointer_selecting=!touch;
	if(touch)return 1;
	if(text_editor_pointer_offset(
		editor,&layout,input->local_x,input->local_y,font,&offset
	)<0){
		editor->pointer_down=false,editor->pointer_selecting=false;
		editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
		return -1;
	}
	return gui_text_editor_set_cursor(editor,offset,editor->shift_pressed);
}

static int text_editor_pointer_motion(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	text_editor_layout layout;
	size_t offset;
	if(!editor->pointer_selecting||editor->pointer_toolbar||
		editor->pointer_target!=TEXT_EDITOR_POINTER_DOCUMENT)return 0;
	if(text_editor_input_layout(editor,width,height,font,&layout)<0)return -1;
	if(text_editor_pointer_offset(
		editor,&layout,input->local_x,input->local_y,font,&offset
	)<0)return -1;
	return gui_text_editor_set_cursor(editor,offset,true);
}

static void text_editor_touch_reset(gui_text_editor*editor){
	editor->touch_active=false;
	editor->touch_scroll_candidate=false;
	editor->touch_scrolling=false;
	editor->touch_start_x=0,editor->touch_start_y=0;
	editor->touch_last_x=0,editor->touch_last_y=0;
	editor->pointer_down=false,editor->pointer_toolbar=false;
	editor->pointer_selecting=false;
	editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
	editor->pointer_action=(gui_text_editor_action)-1;
}

static void text_editor_input_reset(gui_text_editor*editor){
	editor->shift_pressed=false,editor->control_pressed=false,editor->alt_pressed=false;
	text_editor_touch_reset(editor);
	gui_scroll_axis_input_reset(&editor->wheel_input);
	text_editor_context_menu_close(editor);
}

static int text_editor_touch_down(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	int result;
	if(editor->touch_active)return 0;
	editor->touch_active=true,editor->touch_slot=input->slot;
	editor->touch_start_x=input->local_x,editor->touch_start_y=input->local_y;
	editor->touch_last_x=input->local_x,editor->touch_last_y=input->local_y;
	editor->touch_scroll_candidate=false,editor->touch_scrolling=false;
	result=text_editor_pointer_button(editor,input,width,height,font,true,true);
	if(result<0){
		text_editor_touch_reset(editor);
		return result;
	}
	editor->touch_scroll_candidate=
		editor->pointer_target==TEXT_EDITOR_POINTER_DOCUMENT;
	return result;
}

static int text_editor_touch_motion(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	int64_t delta_x,delta_y;
	if(!editor->touch_active||input->slot!=editor->touch_slot)return 0;
	if(!editor->touch_scroll_candidate)
		return text_editor_pointer_motion(editor,input,width,height,font);
	if(!editor->touch_scrolling&&
		text_editor_axis_distance(input->local_x,editor->touch_start_x)<
			TEXT_EDITOR_TOUCH_SCROLL_THRESHOLD&&
		text_editor_axis_distance(input->local_y,editor->touch_start_y)<
			TEXT_EDITOR_TOUCH_SCROLL_THRESHOLD)return 0;
	if(!editor->touch_scrolling){
		editor->touch_scrolling=true;
		editor->pointer_down=false,editor->pointer_selecting=false;
		editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
	}
	delta_x=text_editor_subtract_saturated(editor->touch_last_x,input->local_x);
	delta_y=text_editor_subtract_saturated(editor->touch_last_y,input->local_y);
	editor->touch_last_x=input->local_x,editor->touch_last_y=input->local_y;
	if(gui_text_editor_scroll(editor,delta_x,delta_y)<0)return -1;
	return 1;
}

static int text_editor_touch_up(
	gui_text_editor*editor,const struct window_event_input*input,
	uint32_t width,uint32_t height,const gui_font*font
){
	int result;
	if(!editor->touch_active||input->slot!=editor->touch_slot)return 0;
	if(editor->touch_scrolling){
		text_editor_touch_reset(editor);
		return 1;
	}
	editor->touch_active=false;
	result=text_editor_pointer_button(editor,input,width,height,font,false,true);
	text_editor_touch_reset(editor);
	return result;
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
	int steps;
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
		if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT||editor->context_menu_visible){
			gui_scroll_axis_input_reset(&editor->wheel_input);
			return 0;
		}
		if(!text_editor_input_type_is(input,EV_REL)||!input->input_value)return 0;
		steps=gui_scroll_axis_input_steps(
			&editor->wheel_input,input->input_code,input->input_value
		);
		if(!steps)return 0;
		amount=-(int64_t)steps*text_editor_line_height(font)*TEXT_EDITOR_SCROLL_LINES;
		if(input->input_code==REL_WHEEL||input->input_code==REL_WHEEL_HI_RES)
			return gui_text_editor_scroll(editor,0,amount);
		if(input->input_code==REL_HWHEEL||input->input_code==REL_HWHEEL_HI_RES)
			return gui_text_editor_scroll(editor,amount,0);
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:
		editor->pointer_down=false,editor->pointer_toolbar=false;
		editor->pointer_selecting=false;
		editor->pointer_target=TEXT_EDITOR_POINTER_NONE;
		gui_scroll_axis_input_reset(&editor->wheel_input);
		text_editor_context_menu_close(editor);
		return 0;
	case WINDOW_EVENT_POINTER_LEAVE:
		gui_scroll_axis_input_reset(&editor->wheel_input);
		return 0;
	case WINDOW_EVENT_TOUCH_DOWN:
		text_editor_context_menu_close(editor);
		return text_editor_touch_down(editor,input,width,height,font);
	case WINDOW_EVENT_TOUCH_MOTION:
		return text_editor_touch_motion(editor,input,width,height,font);
	case WINDOW_EVENT_TOUCH_UP:
		return text_editor_touch_up(editor,input,width,height,font);
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!editor->touch_active||input->slot!=editor->touch_slot)return 0;
		text_editor_touch_reset(editor);
		return 1;
	default:return 0;
	}
}
