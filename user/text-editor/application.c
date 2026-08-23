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

int gui_text_editor_dispatch(
	gui_text_editor*editor,gui_text_editor_action action,const char*text
){
	int result;
	if(!editor||action>GUI_TEXT_EDITOR_ACTION_CANCEL){errno=EINVAL;return -1;}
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
			editor,GUI_TEXT_EDITOR_MODE_FIND,editor->find_text
		);
		result=gui_text_editor_find(editor,text,strlen(text),true);
		editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
		return text_editor_dispatch_result(editor,"find",result);
	case GUI_TEXT_EDITOR_ACTION_FIND_NEXT:
		if(!editor->find_text[0])return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_FIND,NULL
		);
		return text_editor_dispatch_result(editor,"find",
			gui_text_editor_find(editor,editor->find_text,strlen(editor->find_text),true));
	case GUI_TEXT_EDITOR_ACTION_REPLACE:
		if(!text)return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_REPLACE_FIND,editor->find_text
		);
		if(strlen(text)>=sizeof(editor->find_text)){errno=ENAMETOOLONG;return -1;}
		strlcpy(editor->find_text,text,sizeof(editor->find_text));
		return text_editor_begin_prompt(
			editor,GUI_TEXT_EDITOR_MODE_REPLACE_WITH,editor->replace_text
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
