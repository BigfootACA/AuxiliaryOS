/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>

static uint32_t text_editor_line_height(const gui_font*font){
	uint32_t height=(uint32_t)font->glyph_height+font->line_gap;
	return height?:1;
}

static uint32_t text_editor_viewport_height(uint32_t height){
	uint32_t fixed=TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+
		TEXT_EDITOR_STATUS_HEIGHT;
	return height>fixed?height-fixed:1;
}

static int text_editor_update_scroll_extents(
	gui_text_editor*editor,uint32_t width,uint32_t height,const gui_font*font
){
	uint32_t viewport_width=width>TEXT_EDITOR_GUTTER_WIDTH?
		width-TEXT_EDITOR_GUTTER_WIDTH:1;
	uint64_t content_width=(uint64_t)editor->max_columns*font->advance+
		TEXT_EDITOR_TEXT_PADDING*2U;
	uint64_t content_height=(uint64_t)editor->line_count*text_editor_line_height(font)+
		TEXT_EDITOR_TEXT_PADDING*2U;
	return gui_scroll_set_extents(
		&editor->scroll,content_width,content_height,
		viewport_width,text_editor_viewport_height(height)
	);
}

int text_editor_reveal_cursor(
	gui_text_editor*editor,uint32_t width,uint32_t height,const gui_font*font
){
	gui_scroll_rect cursor;
	size_t line,column;
	if(!editor||!font||!font->advance){errno=EINVAL;return -1;}
	if(text_editor_update_scroll_extents(editor,width,height,font)<0||
		gui_text_editor_cursor_position(editor,&line,&column)<0)return -1;
	cursor=(gui_scroll_rect){
		.x=(uint64_t)column*font->advance,
		.y=(uint64_t)line*text_editor_line_height(font),
		.width=font->advance,
		.height=text_editor_line_height(font),
	};
	return gui_scroll_reveal(&editor->scroll,&cursor);
}

static bool text_editor_letter(uint16_t code,char*letter){
	static const char upper_row[]="qwertyuiop";
	static const char middle_row[]="asdfghjkl";
	static const char lower_row[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper_row[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle_row[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower_row[code-KEY_Z];return true;}
	return false;
}

static bool text_editor_printable_key(
	const gui_text_editor*editor,uint16_t code,char*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	char letter;
	if(text_editor_letter(code,&letter)){
		if(editor->shift_pressed!=editor->caps_lock)letter=(char)(letter-'a'+'A');
		*value=letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		size_t index=code==KEY_0?9:code-KEY_1;
		*value=editor->shift_pressed?shifted_digits[index]:digits[index];
		return true;
	}
	switch(code){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=editor->shift_pressed?'_':'-';return true;
	case KEY_EQUAL:*value=editor->shift_pressed?'+':'=';return true;
	case KEY_LEFTBRACE:*value=editor->shift_pressed?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=editor->shift_pressed?'}':']';return true;
	case KEY_BACKSLASH:*value=editor->shift_pressed?'|':'\\';return true;
	case KEY_SEMICOLON:*value=editor->shift_pressed?':':';';return true;
	case KEY_APOSTROPHE:*value=editor->shift_pressed?'"':'\'';return true;
	case KEY_GRAVE:*value=editor->shift_pressed?'~':'`';return true;
	case KEY_COMMA:*value=editor->shift_pressed?'<':',';return true;
	case KEY_DOT:*value=editor->shift_pressed?'>':'.';return true;
	case KEY_SLASH:*value=editor->shift_pressed?'?':'/';return true;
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

static int text_editor_prompt_copy(gui_text_editor*editor,bool cut){
	char*clipboard;
	size_t length;
	if(gui_text_edit_copy_selection(&editor->prompt,NULL,0,&length)<0)return -1;
	if(!length)return 0;
	if(length+1>editor->clipboard_capacity){
		if(!(clipboard=realloc(editor->clipboard,length+1)))return -1;
		editor->clipboard=clipboard,editor->clipboard_capacity=length+1;
	}
	if(gui_text_edit_copy_selection(
		&editor->prompt,editor->clipboard,editor->clipboard_capacity,&length
	)<0)return -1;
	editor->clipboard_length=length;
	if(cut)return gui_text_edit_apply_command(
		&editor->prompt,GUI_TEXT_COMMAND_DELETE
	);
	return 1;
}

static int text_editor_prompt_key(
	gui_text_editor*editor,uint16_t code,int32_t value
){
	char printable;
	if(!value)return 0;
	if(code==KEY_ESC)return gui_text_editor_dispatch(
		editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL
	);
	if(code==KEY_ENTER||code==KEY_KPENTER)return text_editor_activate_control(
		editor,TEXT_EDITOR_POINTER_DIALOG_PRIMARY
	);
	if(editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH&&editor->alt_pressed&&code==KEY_A)
		return text_editor_activate_control(editor,TEXT_EDITOR_POINTER_DIALOG_SECONDARY);
	if(editor->control_pressed){
		if(code==KEY_A)return gui_text_edit_apply_command(
			&editor->prompt,GUI_TEXT_COMMAND_SELECT_ALL
		);
		if(code==KEY_C)return text_editor_prompt_copy(editor,false);
		if(code==KEY_X)return text_editor_prompt_copy(editor,true);
		if(code==KEY_V)return editor->clipboard_length?text_editor_prompt_insert(
			editor,editor->clipboard,editor->clipboard_length
		):0;
	}
	switch(code){
	case KEY_LEFT:return gui_text_edit_move_cursor(
		&editor->prompt,editor->control_pressed?
		GUI_TEXT_MOVE_PREVIOUS_WORD:GUI_TEXT_MOVE_PREVIOUS,editor->shift_pressed
	);
	case KEY_RIGHT:return gui_text_edit_move_cursor(
		&editor->prompt,editor->control_pressed?
		GUI_TEXT_MOVE_NEXT_WORD:GUI_TEXT_MOVE_NEXT,editor->shift_pressed
	);
	case KEY_HOME:return gui_text_edit_move_cursor(
		&editor->prompt,GUI_TEXT_MOVE_DOCUMENT_START,editor->shift_pressed
	);
	case KEY_END:return gui_text_edit_move_cursor(
		&editor->prompt,GUI_TEXT_MOVE_DOCUMENT_END,editor->shift_pressed
	);
	case KEY_BACKSPACE:return gui_text_edit_apply_command(
		&editor->prompt,GUI_TEXT_COMMAND_BACKSPACE
	);
	case KEY_DELETE:return gui_text_edit_apply_command(
		&editor->prompt,GUI_TEXT_COMMAND_DELETE
	);
	default:break;
	}
	if(editor->control_pressed||editor->alt_pressed||
		!text_editor_printable_key(editor,code,&printable))return 0;
	return text_editor_prompt_insert(editor,&printable,1);
}

static int text_editor_confirmation_key(gui_text_editor*editor,uint16_t code,int32_t value){
	if(!value)return 0;
	if(code==KEY_ESC||code==KEY_C)return text_editor_activate_control(
		editor,TEXT_EDITOR_POINTER_DIALOG_CANCEL
	);
	if(code==KEY_ENTER||code==KEY_KPENTER||code==KEY_D)
		return text_editor_activate_control(
			editor,TEXT_EDITOR_POINTER_DIALOG_SECONDARY
		);
	if(code==KEY_S)return text_editor_activate_control(
		editor,TEXT_EDITOR_POINTER_DIALOG_PRIMARY
	);
	return 0;
}

static int text_editor_page_move(
	gui_text_editor*editor,int direction,uint32_t height,const gui_font*font
){
	size_t rows=text_editor_viewport_height(height)/text_editor_line_height(font);
	int changed=0;
	if(rows>1)rows--;
	if(!rows)rows=1;
	while(rows--){
		int result=gui_text_editor_move_vertical(
			editor,direction,editor->shift_pressed
		);
		if(result<0)return -1;
		if(!result)break;
		changed=1;
	}
	return changed;
}

static int32_t text_editor_coordinate(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static int text_editor_context_menu_open_at_cursor(
	gui_text_editor*editor,uint32_t width,uint32_t height,const gui_font*font
){
	text_editor_layout layout;
	gui_rect frame={0,0,width,height};
	size_t line,column;
	int64_t x,y;
	if(text_editor_layout_build(editor,&frame,font,&layout)<0||
		gui_text_editor_cursor_position(editor,&line,&column)<0)return -1;
	x=(int64_t)layout.body.x+TEXT_EDITOR_GUTTER_WIDTH+
		TEXT_EDITOR_TEXT_PADDING+(int64_t)((uint64_t)column*font->advance)-
		(int64_t)editor->scroll.offset_x;
	y=(int64_t)layout.body.y+TEXT_EDITOR_TEXT_PADDING+
		(int64_t)((uint64_t)(line+1U)*text_editor_line_height(font))-
		(int64_t)editor->scroll.offset_y;
	text_editor_context_menu_open(
		editor,text_editor_coordinate(x),text_editor_coordinate(y),SIZE_MAX
	);
	return 1;
}

static size_t text_editor_context_menu_edge(
	const gui_text_editor*editor,bool last
){
	size_t count=text_editor_context_menu_control_count();
	if(last)while(count)
		if(text_editor_context_menu_control_enabled(editor,--count))return count;
	for(size_t index=0;index<count;index++)
		if(text_editor_context_menu_control_enabled(editor,index))return index;
	return SIZE_MAX;
}

static size_t text_editor_context_menu_step(
	const gui_text_editor*editor,size_t focus,int direction
){
	size_t count=text_editor_context_menu_control_count(),index=focus;
	if(!count)return SIZE_MAX;
	if(index>=count)return text_editor_context_menu_edge(editor,direction<0);
	for(size_t checked=0;checked<count;checked++){
		index=direction<0?(index?index-1:count-1):(index+1==count?0:index+1);
		if(text_editor_context_menu_control_enabled(editor,index))return index;
	}
	return SIZE_MAX;
}

static int text_editor_context_menu_key(
	gui_text_editor*editor,uint16_t code,int32_t value,
	uint32_t width,uint32_t height,const gui_font*font
){
	bool trigger=code==KEY_MENU||(code==KEY_F10&&editor->shift_pressed);
	if(!editor->context_menu_visible){
		if(value==1&&trigger)
			return text_editor_context_menu_open_at_cursor(
				editor,width,height,font
			);
		return 0;
	}
	if(!value)return 0;
	if(value==1&&(trigger||code==KEY_ESC||code==KEY_BACK)){
		text_editor_context_menu_close(editor);
		return 1;
	}
	if(code==KEY_ENTER||code==KEY_KPENTER){
		if(value!=1||editor->context_menu_focus==SIZE_MAX)return 1;
		return text_editor_activate_control(
			editor,(text_editor_pointer_target)(
				TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE+editor->context_menu_focus
			)
		);
	}
	if(code==KEY_HOME)
		editor->context_menu_focus=text_editor_context_menu_edge(editor,false);
	else if(code==KEY_END)
		editor->context_menu_focus=text_editor_context_menu_edge(editor,true);
	else if(code==KEY_UP)
		editor->context_menu_focus=text_editor_context_menu_step(
			editor,editor->context_menu_focus,-1
		);
	else if(code==KEY_DOWN)
		editor->context_menu_focus=text_editor_context_menu_step(
			editor,editor->context_menu_focus,1
		);
	return 1;
}

static int text_editor_document_key(
	gui_text_editor*editor,uint16_t code,int32_t value,
	uint32_t height,const gui_font*font
){
	char printable;
	if(!value)return 0;
	if(editor->control_pressed){
		if(code==KEY_N)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_NEW,NULL);
		if(code==KEY_O)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_OPEN,NULL);
		if(code==KEY_S)return gui_text_editor_dispatch(editor,
			editor->shift_pressed?GUI_TEXT_EDITOR_ACTION_SAVE_AS:GUI_TEXT_EDITOR_ACTION_SAVE,NULL);
		if(code==KEY_Q)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_QUIT,NULL);
		if(code==KEY_A)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_SELECT_ALL,NULL);
		if(code==KEY_C)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_COPY,NULL);
		if(code==KEY_X)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_CUT,NULL);
		if(code==KEY_V)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_PASTE,NULL);
		if(code==KEY_Z)return gui_text_editor_dispatch(editor,
			editor->shift_pressed?GUI_TEXT_EDITOR_ACTION_REDO:GUI_TEXT_EDITOR_ACTION_UNDO,NULL);
		if(code==KEY_Y)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_REDO,NULL);
		if(code==KEY_F)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_FIND,NULL);
		if(code==KEY_H)return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_REPLACE,NULL);
	}
	if(code==KEY_F3)return gui_text_editor_dispatch(
		editor,GUI_TEXT_EDITOR_ACTION_FIND_NEXT,NULL
	);
	switch(code){
	case KEY_LEFT:return gui_text_editor_move(
		editor,editor->control_pressed?GUI_TEXT_MOVE_PREVIOUS_WORD:
		GUI_TEXT_MOVE_PREVIOUS,editor->shift_pressed
	);
	case KEY_RIGHT:return gui_text_editor_move(
		editor,editor->control_pressed?GUI_TEXT_MOVE_NEXT_WORD:
		GUI_TEXT_MOVE_NEXT,editor->shift_pressed
	);
	case KEY_UP:return gui_text_editor_move_vertical(editor,-1,editor->shift_pressed);
	case KEY_DOWN:return gui_text_editor_move_vertical(editor,1,editor->shift_pressed);
	case KEY_HOME:return gui_text_editor_move(editor,
		editor->control_pressed?GUI_TEXT_MOVE_DOCUMENT_START:
		GUI_TEXT_MOVE_LINE_START,editor->shift_pressed);
	case KEY_END:return gui_text_editor_move(editor,
		editor->control_pressed?GUI_TEXT_MOVE_DOCUMENT_END:
		GUI_TEXT_MOVE_LINE_END,editor->shift_pressed);
	case KEY_PAGEUP:return text_editor_page_move(editor,-1,height,font);
	case KEY_PAGEDOWN:return text_editor_page_move(editor,1,height,font);
	case KEY_BACKSPACE:return gui_text_editor_delete(editor,true);
	case KEY_DELETE:return gui_text_editor_delete(editor,false);
	case KEY_ENTER:case KEY_KPENTER:return gui_text_editor_insert(editor,"\n",1);
	case KEY_TAB:return gui_text_editor_insert(editor,"\t",1);
	case KEY_ESC:{
		bool selected=gui_text_edit_has_selection(&editor->document);
		if(gui_text_edit_set_selection(
			&editor->document,editor->document.cursor,editor->document.cursor
		)<0)return -1;
		return selected;
	}
	default:break;
	}
	if(editor->control_pressed||editor->alt_pressed||
		!text_editor_printable_key(editor,code,&printable))return 0;
	return gui_text_editor_insert(editor,&printable,1);
}

int text_editor_handle_key(
	gui_text_editor*editor,uint16_t code,int32_t value,
	uint32_t width,uint32_t height,const gui_font*font
){
	bool pressed=value!=0;
	int result;
	if(value<0||value>2){errno=EINVAL;return -1;}
	switch(code){
	case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:editor->shift_pressed=pressed;return 0;
	case KEY_LEFTCTRL:case KEY_RIGHTCTRL:editor->control_pressed=pressed;return 0;
	case KEY_LEFTALT:case KEY_RIGHTALT:editor->alt_pressed=pressed;return 0;
	case KEY_CAPSLOCK:if(value==1)editor->caps_lock=!editor->caps_lock;return 0;
	default:break;
	}
	if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
		return text_editor_confirmation_key(editor,code,value);
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)
		return text_editor_prompt_key(editor,code,value);
	if(editor->context_menu_visible||code==KEY_MENU||code==KEY_F10){
		result=text_editor_context_menu_key(
			editor,code,value,width,height,font
		);
		if(result)return result;
	}
	result=text_editor_document_key(editor,code,value,height,font);
	if(result>0&&text_editor_reveal_cursor(editor,width,height,font)<0)return -1;
	return result;
}
