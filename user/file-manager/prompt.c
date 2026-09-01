/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<string.h>

static bool file_manager_prompt_letter(uint16_t code,char*letter){
	static const char upper_row[]="qwertyuiop";
	static const char middle_row[]="asdfghjkl";
	static const char lower_row[]="zxcvbnm";
	if(code>=KEY_Q&&code<=KEY_P){*letter=upper_row[code-KEY_Q];return true;}
	if(code>=KEY_A&&code<=KEY_L){*letter=middle_row[code-KEY_A];return true;}
	if(code>=KEY_Z&&code<=KEY_M){*letter=lower_row[code-KEY_Z];return true;}
	return false;
}

static bool file_manager_prompt_printable(
	const gui_file_manager*manager,uint16_t code,char*value
){
	static const char digits[]="1234567890";
	static const char shifted_digits[]="!@#$%^&*()";
	char letter;
	if(file_manager_prompt_letter(code,&letter)){
		if(manager->shift_pressed!=manager->caps_lock)
			letter=(char)(letter-'a'+'A');
		*value=letter;
		return true;
	}
	if(code>=KEY_1&&code<=KEY_0){
		size_t index=code==KEY_0?9:code-KEY_1;
		*value=manager->shift_pressed?shifted_digits[index]:digits[index];
		return true;
	}
	switch(code){
	case KEY_SPACE:*value=' ';return true;
	case KEY_MINUS:*value=manager->shift_pressed?'_':'-';return true;
	case KEY_EQUAL:*value=manager->shift_pressed?'+':'=';return true;
	case KEY_LEFTBRACE:*value=manager->shift_pressed?'{':'[';return true;
	case KEY_RIGHTBRACE:*value=manager->shift_pressed?'}':']';return true;
	case KEY_BACKSLASH:*value=manager->shift_pressed?'|':'\\';return true;
	case KEY_SEMICOLON:*value=manager->shift_pressed?':':';';return true;
	case KEY_APOSTROPHE:*value=manager->shift_pressed?'"':'\'';return true;
	case KEY_GRAVE:*value=manager->shift_pressed?'~':'`';return true;
	case KEY_COMMA:*value=manager->shift_pressed?'<':',';return true;
	case KEY_DOT:*value=manager->shift_pressed?'>':'.';return true;
	case KEY_SLASH:*value=manager->shift_pressed?'?':'/';return true;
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

static size_t file_manager_prompt_selected_index(const gui_file_manager*manager){
	size_t selected=SIZE_MAX;
	for(size_t index=0;index<manager->model.count;index++)
		if(manager->model.entries[index].selected){
			if(selected!=SIZE_MAX)return SIZE_MAX;
			selected=index;
		}
	return selected;
}

int file_manager_prompt_init(gui_file_manager*manager){
	if(!manager){errno=EINVAL;return -1;}
	return gui_text_edit_init(
		&manager->prompt.edit,manager->prompt.text,
		sizeof(manager->prompt.text),0
	);
}

int gui_file_manager_begin_prompt(
	gui_file_manager*manager,gui_file_manager_prompt_action action
){
	const char*initial="";
	size_t selected;
	int result;
	if(!manager||action>GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION){errno=EINVAL;return -1;}
	if(action==GUI_FILE_MANAGER_PROMPT_RENAME){
		selected=file_manager_prompt_selected_index(manager);
		if(selected==SIZE_MAX)return 0;
		initial=manager->model.entries[selected].name;
	}else if(action==GUI_FILE_MANAGER_PROMPT_COPY||
		action==GUI_FILE_MANAGER_PROMPT_MOVE){
		if(!manager->model.selected_count)return 0;
		initial=manager->current_path;
	}else if(action==GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION)
		initial=manager->current_path;
	result=gui_text_edit_set_text(
		&manager->prompt.edit,initial,strlen(initial)
	);
	if(result<0)return -1;
	manager->prompt.visible=true;
	manager->prompt.action=action;
	file_manager_action_menu_close(manager);
	manager->confirmation=(gui_file_manager_confirmation){0};
	gui_file_manager_clear_error(manager);
	if(initial[0])
		(void)gui_text_edit_set_selection(
			&manager->prompt.edit,0,manager->prompt.edit.length
		);
	return 1;
}

void gui_file_manager_cancel_prompt(gui_file_manager*manager){
	if(manager)manager->prompt.visible=false;
}

int gui_file_manager_submit_prompt(gui_file_manager*manager){
	gui_file_manager_prompt_action action;
	const char*operation;
	int result,saved;
	if(!manager||!manager->prompt.visible){errno=EINVAL;return -1;}
	action=manager->prompt.action;
	manager->prompt.visible=false;
	switch(action){
	case GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY:
		operation="create directory";
		result=gui_file_manager_create_directory(manager,manager->prompt.edit.text);
		break;
	case GUI_FILE_MANAGER_PROMPT_RENAME:
		operation="rename";
		result=gui_file_manager_rename_selection(manager,manager->prompt.edit.text);
		break;
	case GUI_FILE_MANAGER_PROMPT_COPY:
		operation="copy";
		result=gui_file_manager_copy_selection(manager,manager->prompt.edit.text);
		break;
	case GUI_FILE_MANAGER_PROMPT_MOVE:
		operation="move";
		result=gui_file_manager_move_selection(manager,manager->prompt.edit.text);
		break;
	case GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION:
		operation="open location";
		result=gui_file_manager_open_directory(
			manager,manager->prompt.edit.text,true
		);
		break;
	default:errno=EINVAL;return -1;
	}
	if(result<0&&!manager->error.visible){
		saved=errno;
		return gui_file_manager_set_error(
			manager,operation,manager->prompt.edit.text,saved
		);
	}
	return result;
}

int file_manager_prompt_key(gui_file_manager*manager,uint16_t code,int32_t value){
	char printable;
	int result;
	if(!manager||!manager->prompt.visible||value<0||value>2){errno=EINVAL;return -1;}
	if(value!=1&&value!=2)return 0;
	if(code==KEY_ESC){gui_file_manager_cancel_prompt(manager);return 1;}
	if(code==KEY_ENTER||code==KEY_KPENTER){
		result=gui_file_manager_submit_prompt(manager);
		return result<0?result:1;
	}
	if(manager->control_pressed&&code==KEY_A)
		return gui_text_edit_apply_command(
			&manager->prompt.edit,GUI_TEXT_COMMAND_SELECT_ALL
		);
	switch(code){
	case KEY_LEFT:return gui_text_edit_move_cursor(
		&manager->prompt.edit,manager->control_pressed?
		GUI_TEXT_MOVE_PREVIOUS_WORD:GUI_TEXT_MOVE_PREVIOUS,
		manager->shift_pressed
	);
	case KEY_RIGHT:return gui_text_edit_move_cursor(
		&manager->prompt.edit,manager->control_pressed?
		GUI_TEXT_MOVE_NEXT_WORD:GUI_TEXT_MOVE_NEXT,
		manager->shift_pressed
	);
	case KEY_HOME:return gui_text_edit_move_cursor(
		&manager->prompt.edit,GUI_TEXT_MOVE_DOCUMENT_START,
		manager->shift_pressed
	);
	case KEY_END:return gui_text_edit_move_cursor(
		&manager->prompt.edit,GUI_TEXT_MOVE_DOCUMENT_END,
		manager->shift_pressed
	);
	case KEY_BACKSPACE:return gui_text_edit_apply_command(
		&manager->prompt.edit,GUI_TEXT_COMMAND_BACKSPACE
	);
	case KEY_DELETE:return gui_text_edit_apply_command(
		&manager->prompt.edit,GUI_TEXT_COMMAND_DELETE
	);
	default:break;
	}
	if(manager->control_pressed||manager->alt_pressed||
		!file_manager_prompt_printable(manager,code,&printable))return 0;
	return gui_text_edit_insert(&manager->prompt.edit,&printable,1);
}
