/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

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
