/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static int text_editor_path_check(const char*path){
	if(!path||!path[0]){errno=EINVAL;return -1;}
	if(strnlen(path,GUI_TEXT_EDITOR_PATH_MAX)>=GUI_TEXT_EDITOR_PATH_MAX){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static void text_editor_document_reset_state(gui_text_editor*editor){
	text_editor_history_clear(&editor->history);
	editor->revision=editor->saved_revision=0;
	editor->next_revision=1;
	editor->preferred_column_valid=false;
	gui_scroll_init(&editor->scroll);
	text_editor_refresh_metrics(editor);
}

int gui_text_editor_new_document(gui_text_editor*editor){
	if(!editor||!editor->document.text){errno=EINVAL;return -1;}
	if(gui_text_edit_set_text(&editor->document,"",0)<0)return -1;
	editor->path[0]='\0';
	text_editor_document_reset_state(editor);
	text_editor_set_status(editor,"New document",0);
	return 1;
}

int gui_text_editor_open_document(gui_text_editor*editor,const char*path){
	gui_text_edit document;
	char*data=NULL,*buffer;
	size_t length=0;
	int saved;
	if(!editor||!editor->backend){errno=EINVAL;return -1;}
	if(text_editor_path_check(path)<0)return -1;
	if(editor->backend->load(
		editor->backend_opaque,path,&data,&length,GUI_TEXT_EDITOR_DOCUMENT_MAX
	)<0)return -1;
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX||(!data&&length)){
		saved=length>GUI_TEXT_EDITOR_DOCUMENT_MAX?EFBIG:EINVAL;
		free(data),errno=saved;
		return -1;
	}
	if(!(buffer=malloc(length+1))){free(data);return -1;}
	if(length)memcpy(buffer,data,length);
	buffer[length]='\0';
	free(data);
	if(gui_text_edit_init(&document,buffer,length+1,length)<0){
		free(buffer);
		return -1;
	}
	free(editor->document.text);
	editor->document=document;
	if(path!=editor->path)memmove(editor->path,path,strlen(path)+1);
	text_editor_document_reset_state(editor);
	text_editor_set_status(editor,"Opened document",0);
	return 1;
}

int gui_text_editor_save_document_as(gui_text_editor*editor,const char*path){
	if(!editor||!editor->backend){errno=EINVAL;return -1;}
	if(text_editor_path_check(path)<0)return -1;
	if(editor->backend->save(
		editor->backend_opaque,path,editor->document.text,editor->document.length
	)<0)return -1;
	if(path!=editor->path)memmove(editor->path,path,strlen(path)+1);
	editor->saved_revision=editor->revision;
	text_editor_set_status(editor,"Saved document",0);
	return 1;
}

int gui_text_editor_save_document(gui_text_editor*editor){
	if(!editor){errno=EINVAL;return -1;}
	if(!editor->path[0]){errno=ENOENT;return -1;}
	return gui_text_editor_save_document_as(editor,editor->path);
}

int text_editor_begin_prompt(
	gui_text_editor*editor,gui_text_editor_mode mode,const char*initial
){
	size_t length=initial?strlen(initial):0;
	if(!editor||mode==GUI_TEXT_EDITOR_MODE_EDIT||
		mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){errno=EINVAL;return -1;}
	if(length>=sizeof(editor->prompt_buffer)){errno=ENAMETOOLONG;return -1;}
	if(gui_text_edit_set_text(&editor->prompt,initial?:"",length)<0)return -1;
	editor->mode=mode;
	return 1;
}

int text_editor_execute_pending(gui_text_editor*editor){
	gui_text_editor_pending pending;
	int result;
	if(!editor){errno=EINVAL;return -1;}
	pending=editor->pending;
	editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
	editor->resume_pending_after_save=false;
	switch(pending){
	case GUI_TEXT_EDITOR_PENDING_NEW:result=gui_text_editor_new_document(editor);break;
	case GUI_TEXT_EDITOR_PENDING_OPEN:
		result=gui_text_editor_open_document(editor,editor->pending_path);
		break;
	case GUI_TEXT_EDITOR_PENDING_QUIT:editor->quit_requested=true;result=1;break;
	case GUI_TEXT_EDITOR_PENDING_NONE:result=0;break;
	default:errno=EINVAL;return -1;
	}
	editor->pending=GUI_TEXT_EDITOR_PENDING_NONE;
	editor->pending_path[0]='\0';
	return result;
}
