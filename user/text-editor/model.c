/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static bool text_editor_backend_valid(const gui_text_editor_backend_ops*backend){
	return backend&&backend->load&&backend->save;
}

void text_editor_set_status(gui_text_editor*editor,const char*message,int code){
	if(!editor)return;
	editor->status_code=code;
	if(!message)editor->status[0]='\0';
	else strlcpy(editor->status,message,sizeof(editor->status));
}

void text_editor_invalidate_line_cache(gui_text_editor*editor){
	if(!editor)return;
	editor->cached_line=0;
	editor->cached_offset=0;
}

static size_t text_editor_next_offset(const gui_text_edit*edit,size_t offset){
	size_t used;
	uint32_t code;
	if(offset>=edit->length)return edit->length;
	if(gui_utf8_decode(edit->text+offset,edit->length-offset,&used,&code)<0)
		return edit->length;
	return offset+used;
}

static size_t text_editor_previous_offset(const gui_text_edit*edit,size_t offset){
	if(!offset)return 0;
	offset--;
	while(offset&&((unsigned char)edit->text[offset]&0xc0)==0x80)offset--;
	return offset;
}

static size_t text_editor_character_width(uint32_t code,size_t column){
	if(code=='\t')return TEXT_EDITOR_TAB_COLUMNS-column%TEXT_EDITOR_TAB_COLUMNS;
	return 1;
}

void text_editor_refresh_metrics(gui_text_editor*editor){
	size_t offset=0,column=0,maximum=0,lines=1;
	while(offset<editor->document.length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			editor->document.text+offset,editor->document.length-offset,&used,&code
		)<0)break;
		offset+=used;
		if(code=='\n'){
			if(column>maximum)maximum=column;
			column=0,lines++;
		}else column+=text_editor_character_width(code,column);
	}
	if(column>maximum)maximum=column;
	editor->line_count=lines;
	editor->max_columns=maximum?:1;
	text_editor_invalidate_line_cache(editor);
}

static void text_editor_update_line_width(
	gui_text_editor*editor,size_t start,size_t affected_end
){
	size_t position=start,column=0;
	while(position&&editor->document.text[position-1]!='\n')position--;
	while(position<editor->document.length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			editor->document.text+position,editor->document.length-position,&used,&code
		)<0)break;
		position+=used;
		if(code=='\n'){
			if(column>editor->max_columns)editor->max_columns=column;
			column=0;
			if(position>affected_end)return;
		}else column+=text_editor_character_width(code,column);
	}
	if(column>editor->max_columns)editor->max_columns=column;
}

static int text_editor_reserve(gui_text_editor*editor,size_t length){
	size_t capacity,required;
	char*buffer;
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	required=length+1;
	if(required<=editor->document.capacity)return 0;
	capacity=editor->document.capacity?:256;
	while(capacity<required){
		if(capacity>(GUI_TEXT_EDITOR_DOCUMENT_MAX+1U)/2U){
			capacity=GUI_TEXT_EDITOR_DOCUMENT_MAX+1U;
			break;
		}
		capacity*=2;
	}
	if(!(buffer=realloc(editor->document.text,capacity)))return -1;
	editor->document.text=buffer;
	editor->document.capacity=capacity;
	return 0;
}

static bool text_editor_source_overlaps(
	const gui_text_editor*editor,const char*text,size_t length
){
	uintptr_t source,source_end,buffer,buffer_end;
	if(!length)return false;
	source=(uintptr_t)text,buffer=(uintptr_t)editor->document.text;
	source_end=length>UINTPTR_MAX-source?UINTPTR_MAX:source+length;
	buffer_end=editor->document.length+1>UINTPTR_MAX-buffer?
		UINTPTR_MAX:buffer+editor->document.length+1;
	return source<buffer_end&&buffer<source_end;
}

int text_editor_replace_raw(
	gui_text_editor*editor,size_t start,size_t end,
	const char*text,size_t length
){
	size_t old_cursor,old_anchor,old_length,removed_lines=0,inserted_lines=0;
	bool entire_document;
	int result;
	if(!editor||start>end||end>editor->document.length||(!text&&length)){
		errno=EINVAL;
		return -1;
	}
	if(text_editor_source_overlaps(editor,text,length)){errno=EINVAL;return -1;}
	old_cursor=editor->document.cursor,old_anchor=editor->document.anchor;
	entire_document=start==0&&end==editor->document.length;
	if(gui_text_edit_set_selection(&editor->document,start,end)<0)return -1;
	editor->document.cursor=old_cursor,editor->document.anchor=old_anchor;
	if(length>SIZE_MAX-(editor->document.length-(end-start))){errno=EOVERFLOW;return -1;}
	old_length=editor->document.length-(end-start)+length;
	if(text_editor_reserve(editor,old_length)<0)return -1;
	for(size_t index=start;index<end;index++)if(editor->document.text[index]=='\n')removed_lines++;
	for(size_t index=0;index<length;index++)if(text[index]=='\n')inserted_lines++;
	if(gui_text_edit_set_selection(&editor->document,start,end)<0)return -1;
	result=gui_text_edit_insert(&editor->document,text,length);
	if(result<0)return -1;
	if(entire_document)text_editor_refresh_metrics(editor);
	else{
		editor->line_count=editor->line_count-removed_lines+inserted_lines;
		if(!editor->line_count)editor->line_count=1;
		text_editor_update_line_width(editor,start,start+length);
		text_editor_invalidate_line_cache(editor);
	}
	return result;
}

int text_editor_replace_range(
	gui_text_editor*editor,size_t start,size_t end,
	const char*text,size_t length,bool record
){
	gui_text_editor_history_entry entry={0};
	size_t bytes,old_cursor,old_anchor;
	bool retain=false;
	int result;
	if(!editor||start>end||end>editor->document.length||(!text&&length)){
		errno=EINVAL;
		return -1;
	}
	if(start==end&&!length)return 0;
	old_cursor=editor->document.cursor,old_anchor=editor->document.anchor;
	if(gui_text_edit_set_selection(&editor->document,start,end)<0)return -1;
	editor->document.cursor=old_cursor,editor->document.anchor=old_anchor;
	if(length>SIZE_MAX-(editor->document.length-(end-start))){
		errno=EOVERFLOW;
		return -1;
	}
	if(editor->document.length-(end-start)+length>GUI_TEXT_EDITOR_DOCUMENT_MAX){
		errno=EFBIG;
		return -1;
	}
	entry=(gui_text_editor_history_entry){
		.offset=start,
		.removed_length=end-start,
		.inserted_length=length,
		.cursor_before=old_cursor,
		.anchor_before=old_anchor,
		.revision_before=editor->revision,
		.revision_after=editor->next_revision,
	};
	bytes=entry.removed_length+entry.inserted_length;
	if(record&&bytes<=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX){
		if(entry.removed_length){
			if(!(entry.removed=malloc(entry.removed_length)))return -1;
			memcpy(entry.removed,editor->document.text+start,entry.removed_length);
		}
		if(entry.inserted_length){
			if(!(entry.inserted=malloc(entry.inserted_length))){
				free(entry.removed);
				return -1;
			}
			memcpy(entry.inserted,text,entry.inserted_length);
		}
		if(text_editor_history_prepare(&editor->history,bytes)<0){
			free(entry.removed),free(entry.inserted);
			return -1;
		}
		retain=true;
	}
	result=text_editor_replace_raw(editor,start,end,text,length);
	if(result<0){free(entry.removed),free(entry.inserted);return -1;}
	editor->revision=editor->next_revision++;
	entry.cursor_after=editor->document.cursor;
	entry.anchor_after=editor->document.anchor;
	entry.revision_after=editor->revision;
	if(retain)text_editor_history_commit(&editor->history,&entry);
	else if(record)text_editor_history_clear(&editor->history);
	editor->preferred_column_valid=false;
	/*
	 * The status line carries transient messages; the dirty state already has
	 * its own indicator, so an edit just retires whatever was shown before.
	 */
	text_editor_set_status(editor,NULL,0);
	return result;
}

int gui_text_editor_init(
	gui_text_editor*editor,const gui_text_editor_backend_ops*backend,
	void*backend_opaque
){
	char*buffer,*prompt;
	if(!editor){errno=EINVAL;return -1;}
	backend=backend?:gui_text_editor_posix_backend();
	if(!text_editor_backend_valid(backend)){errno=EINVAL;return -1;}
	memset(editor,0,sizeof(*editor));
	if(!(buffer=malloc(256)))return -1;
	if(!(prompt=malloc(256))){free(buffer);return -1;}
	buffer[0]=0,prompt[0]=0;
	if(gui_text_edit_init(&editor->document,buffer,256,0)<0||
		gui_text_edit_init(&editor->prompt,prompt,256,0)<0){
		free(buffer),free(prompt);
		memset(editor,0,sizeof(*editor));
		return -1;
	}
	editor->backend=backend,editor->backend_opaque=backend_opaque;
	editor->line_count=1,editor->max_columns=1;
	editor->next_revision=1;
	editor->mode=GUI_TEXT_EDITOR_MODE_EDIT;
	editor->pointer_action=(gui_text_editor_action)-1;
	editor->context_menu_focus=SIZE_MAX;
	editor->focused=true;
	gui_scroll_init(&editor->scroll);
	text_editor_invalidate_line_cache(editor);
	text_editor_set_status(editor,"New document",0);
	return 0;
}

int gui_text_editor_destroy(gui_text_editor*editor){
	if(!editor)return 0;
	text_editor_history_destroy(&editor->history);
	free(editor->document.text);
	free(editor->prompt.text);
	free(editor->clipboard);
	free(editor->find_text);
	free(editor->replace_text);
	editor->document=(gui_text_edit){0};
	editor->prompt=(gui_text_edit){0};
	editor->clipboard=NULL,editor->clipboard_length=editor->clipboard_capacity=0;
	editor->find_text=NULL,editor->find_length=editor->find_capacity=0;
	editor->replace_text=NULL,editor->replace_length=editor->replace_capacity=0;
	editor->backend=NULL;
	return 0;
}

bool gui_text_editor_modified(const gui_text_editor*editor){
	return editor&&editor->revision!=editor->saved_revision;
}

int gui_text_editor_insert(gui_text_editor*editor,const char*text,size_t length){
	size_t start,end;
	if(!editor||(!text&&length)){errno=EINVAL;return -1;}
	if(gui_text_edit_selection(&editor->document,&start,&end)<0)return -1;
	return text_editor_replace_range(editor,start,end,text,length,true);
}

int gui_text_editor_delete(gui_text_editor*editor,bool backwards){
	size_t start,end;
	if(!editor){errno=EINVAL;return -1;}
	if(gui_text_edit_selection(&editor->document,&start,&end)<0)return -1;
	if(start==end){
		if(backwards)start=text_editor_previous_offset(&editor->document,start);
		else end=text_editor_next_offset(&editor->document,end);
	}
	return text_editor_replace_range(editor,start,end,NULL,0,true);
}

int gui_text_editor_copy(gui_text_editor*editor){
	char*clipboard;
	size_t length;
	if(!editor){errno=EINVAL;return -1;}
	if(gui_text_edit_copy_selection(&editor->document,NULL,0,&length)<0)return -1;
	if(!length)return 0;
	if(length>GUI_TEXT_EDITOR_CLIPBOARD_MAX){errno=EFBIG;return -1;}
	if(length+1>editor->clipboard_capacity){
		if(!(clipboard=realloc(editor->clipboard,length+1)))return -1;
		editor->clipboard=clipboard,editor->clipboard_capacity=length+1;
	}
	if(gui_text_edit_copy_selection(
		&editor->document,editor->clipboard,editor->clipboard_capacity,&length
	)<0)return -1;
	editor->clipboard_length=length;
	if(editor->backend->clipboard_set&&editor->backend->clipboard_set(
		editor->backend_opaque,editor->clipboard,editor->clipboard_length
	)<0){
		int saved=errno;
		text_editor_set_status(editor,"Copied locally; system clipboard unavailable",saved);
		errno=saved;
		return 1;
	}
	text_editor_set_status(editor,"Copied selection",0);
	return 1;
}

int gui_text_editor_cut(gui_text_editor*editor){
	int result=gui_text_editor_copy(editor);
	if(result<=0)return result;
	return gui_text_editor_delete(editor,false);
}

int gui_text_editor_paste(gui_text_editor*editor){
	char*clipboard=NULL;
	size_t length=0;
	int saved;
	if(!editor){errno=EINVAL;return -1;}
	if(editor->backend->clipboard_get&&editor->backend->clipboard_get(
		editor->backend_opaque,&clipboard,&length,GUI_TEXT_EDITOR_CLIPBOARD_MAX
	)<0){
		saved=errno;
		free(clipboard);
		if(saved!=ENODATA&&saved!=ENOTSUP&&saved!=ENOSYS&&!editor->clipboard_length){
			errno=saved;
			return -1;
		}
	}else{
		if(length>GUI_TEXT_EDITOR_CLIPBOARD_MAX||(!clipboard&&length)){
			free(clipboard);
			errno=E2BIG;
			return -1;
		}
		if(clipboard)clipboard[length]='\0';
		free(editor->clipboard);
		editor->clipboard=clipboard;
		editor->clipboard_length=length;
		editor->clipboard_capacity=length+1;
	}
	if(!editor->clipboard_length)return 0;
	return gui_text_editor_insert(editor,editor->clipboard,editor->clipboard_length);
}

int gui_text_editor_set_cursor(
	gui_text_editor*editor,size_t offset,bool extend
){
	size_t old_cursor,old_anchor;
	if(!editor){errno=EINVAL;return -1;}
	old_cursor=editor->document.cursor,old_anchor=editor->document.anchor;
	if(gui_text_edit_set_selection(
		&editor->document,extend?editor->document.anchor:offset,offset
	)<0)return -1;
	editor->preferred_column_valid=false;
	return old_cursor!=editor->document.cursor||old_anchor!=editor->document.anchor;
}

int gui_text_editor_move(
	gui_text_editor*editor,gui_text_edit_move move,bool extend
){
	int result;
	if(!editor){errno=EINVAL;return -1;}
	result=gui_text_edit_move_cursor(&editor->document,move,extend);
	if(result>=0)editor->preferred_column_valid=false;
	return result;
}

int gui_text_editor_cursor_position(
	const gui_text_editor*editor,size_t*line,size_t*column
){
	size_t offset=0,current_line=0,current_column=0;
	if(!editor||!line||!column||editor->document.cursor>editor->document.length){
		errno=EINVAL;
		return -1;
	}
	while(offset<editor->document.cursor){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			editor->document.text+offset,editor->document.cursor-offset,&used,&code
		)<0)return -1;
		offset+=used;
		if(code=='\n')current_line++,current_column=0;
		else current_column+=text_editor_character_width(code,current_column);
	}
	*line=current_line,*column=current_column;
	return 0;
}

static int text_editor_line_start(
	gui_text_editor*editor,size_t line,size_t*offset
){
	size_t current,position;
	if(line>=editor->line_count){*offset=editor->document.length;return 0;}
	if(line<editor->cached_line)text_editor_invalidate_line_cache(editor);
	current=editor->cached_line,position=editor->cached_offset;
	while(current<line&&position<editor->document.length){
		if(editor->document.text[position++]=='\n')current++;
	}
	editor->cached_line=current,editor->cached_offset=position;
	*offset=position;
	return 0;
}

int gui_text_editor_offset_at(
	gui_text_editor*editor,size_t line,size_t column,size_t*offset
){
	size_t position,current_column=0;
	if(!editor||!offset){errno=EINVAL;return -1;}
	text_editor_line_start(editor,line,&position);
	while(position<editor->document.length&&editor->document.text[position]!='\n'){
		size_t used,next_column;
		uint32_t code;
		if(gui_utf8_decode(
			editor->document.text+position,editor->document.length-position,&used,&code
		)<0)return -1;
		next_column=current_column+text_editor_character_width(code,current_column);
		if(column<next_column){
			if(column-current_column>=(next_column-current_column+1)/2)position+=used;
			break;
		}
		position+=used,current_column=next_column;
		if(column==current_column)break;
	}
	*offset=position;
	return 0;
}

int gui_text_editor_move_vertical(
	gui_text_editor*editor,int direction,bool extend
){
	size_t line,column,target,offset,old;
	if(!editor||(direction!=-1&&direction!=1)){errno=EINVAL;return -1;}
	if(gui_text_editor_cursor_position(editor,&line,&column)<0)return -1;
	if(!editor->preferred_column_valid)
		editor->preferred_column=column,editor->preferred_column_valid=true;
	if(direction<0){if(!line)return 0;target=line-1;}
	else{if(line+1>=editor->line_count)return 0;target=line+1;}
	if(gui_text_editor_offset_at(editor,target,editor->preferred_column,&offset)<0)return -1;
	old=editor->document.cursor;
	if(gui_text_edit_set_selection(
		&editor->document,extend?editor->document.anchor:offset,offset
	)<0)return -1;
	return old!=offset;
}

int gui_text_editor_scroll(gui_text_editor*editor,int64_t x,int64_t y){
	uint64_t old_x,old_y;
	if(!editor){errno=EINVAL;return -1;}
	old_x=editor->scroll.offset_x,old_y=editor->scroll.offset_y;
	if(gui_scroll_by(&editor->scroll,x,y)<0)return -1;
	return old_x!=editor->scroll.offset_x||old_y!=editor->scroll.offset_y;
}
