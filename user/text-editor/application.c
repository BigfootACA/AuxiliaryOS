/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static int text_editor_queue_pending(
	gui_text_editor*editor,gui_text_editor_pending pending,const char*path
){
	if(path){
		if(strnlen(path,sizeof(editor->pending_path))>=sizeof(editor->pending_path)){
			errno=ENAMETOOLONG;
			return -1;
		}
		strlcpy(editor->pending_path,path,sizeof(editor->pending_path));
	}else editor->pending_path[0]='\0';
	editor->pending=pending;
	editor->mode=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD;
	return 1;
}

static int text_editor_dispatch_result(
	gui_text_editor*editor,const char*operation,int result
){
	char message[GUI_TEXT_EDITOR_STATUS_MAX];
	int saved;
	if(result>=0)return result;
	saved=errno?:EIO;
	snprintf(message,sizeof(message),"%s failed (%d)",operation,saved);
	text_editor_set_status(editor,message,saved);
	errno=saved;
	return -1;
}

static int text_editor_save_as_dispatch(
	gui_text_editor*editor,const char*text
){
	int result;
	if(!text)return text_editor_begin_prompt(
		editor,GUI_TEXT_EDITOR_MODE_SAVE_AS,editor->path
	);
	result=gui_text_editor_save_document_as(editor,text);
	if(result<0)return result;
	editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
	if(editor->resume_pending_after_save)return text_editor_execute_pending(editor);
	return result;
}

static int text_editor_submit_prompt(gui_text_editor*editor){
	gui_text_editor_mode mode=editor->mode;
	const char*text=editor->prompt.text;
	size_t length=editor->prompt.length;
	int result;
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_OPEN:
		return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_OPEN,text);
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:
		return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_SAVE_AS,text);
	case GUI_TEXT_EDITOR_MODE_FIND:
		return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_FIND,text);
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:
		return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_REPLACE,text);
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:
		result=gui_text_editor_replace_next(
			editor,text_editor_find_text(editor),editor->find_length,
			text,length,true
		);
		editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
		return text_editor_dispatch_result(editor,"replace",result);
	case GUI_TEXT_EDITOR_MODE_EDIT:
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:break;
	}
	errno=EINVAL;
	return -1;
}

static int text_editor_submit_replace_all(gui_text_editor*editor){
	size_t count;
	int result;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_REPLACE_WITH){errno=EINVAL;return -1;}
	result=gui_text_editor_replace_all(
		editor,text_editor_find_text(editor),editor->find_length,
		editor->prompt.text,editor->prompt.length,&count
	);
	editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
	return text_editor_dispatch_result(editor,"replace all",result);
}

static int text_editor_confirm_save(gui_text_editor*editor){
	int result;
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){errno=EINVAL;return -1;}
	if(!editor->path[0]){
		editor->resume_pending_after_save=true;
		return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_SAVE_AS,NULL
		);
	}
	result=gui_text_editor_save_document(editor);
	if(result<0)return text_editor_dispatch_result(editor,"save",result);
	return text_editor_execute_pending(editor);
}

int gui_text_editor_dispatch(
	gui_text_editor*editor,gui_text_editor_action action,const char*text
){
	int result;
	if(!editor||action>GUI_TEXT_EDITOR_ACTION_CANCEL){errno=EINVAL;return -1;}
	text_editor_context_menu_close(editor);
	switch(action){
	case GUI_TEXT_EDITOR_ACTION_NEW:
		result=gui_text_editor_modified(editor)?
			text_editor_queue_pending(editor,GUI_TEXT_EDITOR_PENDING_NEW,NULL):
			gui_text_editor_new_document(editor);
		return text_editor_dispatch_result(editor,"new",result);
	case GUI_TEXT_EDITOR_ACTION_OPEN:
		if(!text)return text_editor_begin_prompt(editor,GUI_TEXT_EDITOR_MODE_OPEN,editor->path);
		result=gui_text_editor_modified(editor)?
			text_editor_queue_pending(editor,GUI_TEXT_EDITOR_PENDING_OPEN,text):
			gui_text_editor_open_document(editor,text);
		if(result>=0&&editor->pending==GUI_TEXT_EDITOR_PENDING_NONE)
			editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
		return text_editor_dispatch_result(editor,"open",result);
	case GUI_TEXT_EDITOR_ACTION_SAVE:
		result=editor->path[0]?gui_text_editor_save_document(editor):
			text_editor_begin_prompt(editor,GUI_TEXT_EDITOR_MODE_SAVE_AS,NULL);
		return text_editor_dispatch_result(editor,"save",result);
	case GUI_TEXT_EDITOR_ACTION_SAVE_AS:
		return text_editor_dispatch_result(
			editor,"save",text_editor_save_as_dispatch(editor,text)
		);
	case GUI_TEXT_EDITOR_ACTION_CUT:
		return text_editor_dispatch_result(editor,"cut",gui_text_editor_cut(editor));
	case GUI_TEXT_EDITOR_ACTION_COPY:
		return text_editor_dispatch_result(editor,"copy",gui_text_editor_copy(editor));
	case GUI_TEXT_EDITOR_ACTION_PASTE:
		return text_editor_dispatch_result(editor,"paste",gui_text_editor_paste(editor));
	case GUI_TEXT_EDITOR_ACTION_UNDO:
		return text_editor_dispatch_result(editor,"undo",gui_text_editor_undo(editor));
	case GUI_TEXT_EDITOR_ACTION_REDO:
		return text_editor_dispatch_result(editor,"redo",gui_text_editor_redo(editor));
	case GUI_TEXT_EDITOR_ACTION_FIND:
		if(!text)return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_FIND,text_editor_find_text(editor)
		);
		result=gui_text_editor_find(editor,text,strlen(text),true);
		editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
		return text_editor_dispatch_result(editor,"find",result);
	case GUI_TEXT_EDITOR_ACTION_FIND_NEXT:
		if(!editor->find_length)return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_FIND,NULL
		);
		return text_editor_dispatch_result(editor,"find",
			gui_text_editor_find(
				editor,text_editor_find_text(editor),editor->find_length,true
			));
	case GUI_TEXT_EDITOR_ACTION_REPLACE:
		if(!text)return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_REPLACE_FIND,text_editor_find_text(editor)
		);
		if(text_editor_set_find_text(editor,text,strlen(text))<0)return -1;
		return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_REPLACE_WITH,text_editor_replace_text(editor)
		);
	case GUI_TEXT_EDITOR_ACTION_SELECT_ALL:
		return text_editor_dispatch_result(editor,"select",
			gui_text_edit_apply_command(&editor->document,GUI_TEXT_COMMAND_SELECT_ALL));
	case GUI_TEXT_EDITOR_ACTION_QUIT:
		result=gui_text_editor_modified(editor)?
			text_editor_queue_pending(editor,GUI_TEXT_EDITOR_PENDING_QUIT,NULL):
			(editor->quit_requested=true,1);
		return result;
	case GUI_TEXT_EDITOR_ACTION_CONFIRM_DISCARD:
		return text_editor_dispatch_result(editor,"discard",text_editor_execute_pending(editor));
	case GUI_TEXT_EDITOR_ACTION_CANCEL:
		editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
		editor->pending=GUI_TEXT_EDITOR_PENDING_NONE;
		editor->pending_path[0]='\0';
		editor->resume_pending_after_save=false;
		return 1;
	}
	errno=EINVAL;
	return -1;
}

int text_editor_activate_control(
	gui_text_editor*editor,text_editor_pointer_target target
){
	size_t index;
	if(!editor){errno=EINVAL;return -1;}
	if(target>=TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE){
		index=(size_t)(target-TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE);
		if(index>=text_editor_context_menu_control_count()){
			errno=EINVAL;
			return -1;
		}
		if(!text_editor_context_menu_control_enabled(editor,index)){
			errno=EACCES;
			return -1;
		}
		text_editor_context_menu_close(editor);
		return gui_text_editor_dispatch(
			editor,text_editor_context_menu_control_action(index),NULL
		);
	}
	if(target>=TEXT_EDITOR_POINTER_TOOLBAR_BASE){
		index=(size_t)(target-TEXT_EDITOR_POINTER_TOOLBAR_BASE);
		if(index>=text_editor_toolbar_control_count()){
			errno=EINVAL;
			return -1;
		}
		if(!text_editor_toolbar_control_enabled(editor,index)){
			errno=EACCES;
			return -1;
		}
		return gui_text_editor_dispatch(
			editor,text_editor_toolbar_control_action(index),NULL
		);
	}
	switch(target){
	case TEXT_EDITOR_POINTER_DIALOG_PRIMARY:
		if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
			return text_editor_confirm_save(editor);
		return text_editor_submit_prompt(editor);
	case TEXT_EDITOR_POINTER_DIALOG_SECONDARY:
		if(editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH)
			return text_editor_submit_replace_all(editor);
		if(editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){errno=EINVAL;return -1;}
		return gui_text_editor_dispatch(
			editor,GUI_TEXT_EDITOR_ACTION_CONFIRM_DISCARD,NULL
		);
	case TEXT_EDITOR_POINTER_DIALOG_CANCEL:
		return gui_text_editor_dispatch(editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL);
	case TEXT_EDITOR_POINTER_NONE:
	case TEXT_EDITOR_POINTER_DOCUMENT:
	case TEXT_EDITOR_POINTER_PROMPT_FIELD:
	case TEXT_EDITOR_POINTER_TOOLBAR_BASE:
	case TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE:break;
	}
	errno=EINVAL;
	return -1;
}
