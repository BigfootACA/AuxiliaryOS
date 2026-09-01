/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

#define TEXT_EDITOR_HISTORY_INITIAL_CAPACITY 16U

static size_t text_editor_history_entry_bytes(
	const gui_text_editor_history_entry*entry
){
	return entry->removed_length+entry->inserted_length;
}

static void text_editor_history_entry_clear(
	gui_text_editor_history_entry*entry
){
	free(entry->removed),free(entry->inserted);
	*entry=(gui_text_editor_history_entry){0};
}

static gui_text_editor_history_entry*text_editor_history_entry(
	gui_text_editor_history*history,size_t index
){
	return &history->entries[(history->start+index)%history->capacity];
}

static int text_editor_history_reserve(gui_text_editor_history*history,size_t required){
	gui_text_editor_history_entry*entries;
	const size_t maximum=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX/sizeof(*entries);
	size_t capacity=history->capacity?:TEXT_EDITOR_HISTORY_INITIAL_CAPACITY;
	if(required<=history->capacity)return 0;
	if(required>maximum){errno=EOVERFLOW;return -1;}
	while(capacity<required){
		if(capacity>maximum/2U){capacity=maximum;break;}
		capacity*=2U;
	}
	if(!history->start){
		if(!(entries=realloc(history->entries,capacity*sizeof(*entries))))return -1;
	}else{
		if(!(entries=malloc(capacity*sizeof(*entries))))return -1;
		for(size_t index=0;index<history->count;index++)
			entries[index]=*text_editor_history_entry(history,index);
		free(history->entries);
	}
	history->entries=entries,history->capacity=capacity,history->start=0;
	return 0;
}

void text_editor_history_clear(gui_text_editor_history*history){
	if(!history)return;
	for(size_t index=0;index<history->count;index++)
		text_editor_history_entry_clear(text_editor_history_entry(history,index));
	history->count=history->index=history->bytes=history->start=0;
}

void text_editor_history_destroy(gui_text_editor_history*history){
	if(!history)return;
	text_editor_history_clear(history);
	free(history->entries);
	history->entries=NULL,history->capacity=0;
}

void text_editor_history_discard_redo(gui_text_editor_history*history){
	if(!history)return;
	while(history->count>history->index){
		size_t index=--history->count;
		gui_text_editor_history_entry*entry=text_editor_history_entry(history,index);
		history->bytes-=text_editor_history_entry_bytes(entry);
		text_editor_history_entry_clear(entry);
	}
	if(!history->count)history->start=0;
}

static void text_editor_history_remove_first(gui_text_editor_history*history){
	gui_text_editor_history_entry*entry=text_editor_history_entry(history,0);
	size_t bytes=text_editor_history_entry_bytes(entry);
	text_editor_history_entry_clear(entry);
	history->start=(history->start+1U)%history->capacity;
	history->count--;
	if(history->index)history->index--;
	history->bytes-=bytes;
	if(!history->count)history->start=0;
}

int text_editor_history_prepare(gui_text_editor_history*history,size_t bytes){
	const size_t maximum=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX/sizeof(*history->entries);
	size_t retained_count,retained_bytes,first=0;
	if(!history||!bytes||bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX){errno=EINVAL;return -1;}
	retained_count=history->index,retained_bytes=history->bytes;
	for(size_t index=history->index;index<history->count;index++)
		retained_bytes-=text_editor_history_entry_bytes(text_editor_history_entry(history,index));
	while(retained_count&&(retained_count>=maximum||
		retained_bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX-bytes)){
		retained_bytes-=text_editor_history_entry_bytes(text_editor_history_entry(history,first++));
		retained_count--;
	}
	return text_editor_history_reserve(history,retained_count+1U);
}

int text_editor_history_commit(
	gui_text_editor_history*history,gui_text_editor_history_entry*entry
){
	const size_t maximum=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX/sizeof(*history->entries);
	size_t bytes;
	if(!history||!entry){errno=EINVAL;return -1;}
	bytes=text_editor_history_entry_bytes(entry);
	if(bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX){errno=EFBIG;return -1;}
	text_editor_history_discard_redo(history);
	while(history->count&&(history->count>=maximum||
		history->bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX-bytes))
		text_editor_history_remove_first(history);
	if(history->count>=history->capacity){errno=ENOSPC;return -1;}
	*text_editor_history_entry(history,history->count++)=*entry;
	history->index=history->count;
	history->bytes+=bytes;
	*entry=(gui_text_editor_history_entry){0};
	return 0;
}

int gui_text_editor_undo(gui_text_editor*editor){
	gui_text_editor_history_entry*entry;
	if(!editor){errno=EINVAL;return -1;}
	if(!editor->history.index)return 0;
	entry=text_editor_history_entry(&editor->history,editor->history.index-1U);
	if(text_editor_replace_raw(
		editor,entry->offset,entry->offset+entry->inserted_length,
		entry->removed,entry->removed_length
	)<0)return -1;
	editor->document.cursor=entry->cursor_before;
	editor->document.anchor=entry->anchor_before;
	editor->revision=entry->revision_before;
	editor->history.index--;
	editor->preferred_column_valid=false;
	text_editor_set_status(editor,"Undo",0);
	return 1;
}

int gui_text_editor_redo(gui_text_editor*editor){
	gui_text_editor_history_entry*entry;
	if(!editor){errno=EINVAL;return -1;}
	if(editor->history.index>=editor->history.count)return 0;
	entry=text_editor_history_entry(&editor->history,editor->history.index);
	if(text_editor_replace_raw(
		editor,entry->offset,entry->offset+entry->removed_length,
		entry->inserted,entry->inserted_length
	)<0)return -1;
	editor->document.cursor=entry->cursor_after;
	editor->document.anchor=entry->anchor_after;
	editor->revision=entry->revision_after;
	editor->history.index++;
	editor->preferred_column_valid=false;
	text_editor_set_status(editor,"Redo",0);
	return 1;
}
