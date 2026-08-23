/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<stdlib.h>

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

void text_editor_history_clear(gui_text_editor_history*history){
	if(!history)return;
	for(size_t index=0;index<history->count;index++)
		text_editor_history_entry_clear(&history->entries[index]);
	history->count=history->index=history->bytes=0;
}

void text_editor_history_discard_redo(gui_text_editor_history*history){
	if(!history)return;
	while(history->count>history->index){
		size_t index=--history->count;
		history->bytes-=text_editor_history_entry_bytes(&history->entries[index]);
		text_editor_history_entry_clear(&history->entries[index]);
	}
}

static void text_editor_history_remove_first(gui_text_editor_history*history){
	size_t bytes=text_editor_history_entry_bytes(&history->entries[0]);
	text_editor_history_entry_clear(&history->entries[0]);
	for(size_t index=1;index<history->count;index++)
		history->entries[index-1]=history->entries[index];
	history->entries[history->count-1]=(gui_text_editor_history_entry){0};
	history->count--;
	if(history->index)history->index--;
	history->bytes-=bytes;
}

int text_editor_history_commit(
	gui_text_editor_history*history,gui_text_editor_history_entry*entry
){
	size_t bytes;
	if(!history||!entry){errno=EINVAL;return -1;}
	bytes=text_editor_history_entry_bytes(entry);
	if(bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX){errno=EFBIG;return -1;}
	text_editor_history_discard_redo(history);
	while(history->count&&(history->count>=GUI_TEXT_EDITOR_HISTORY_MAX||
		history->bytes>GUI_TEXT_EDITOR_HISTORY_BYTES_MAX-bytes))
		text_editor_history_remove_first(history);
	history->entries[history->count++]=*entry;
	history->index=history->count;
	history->bytes+=bytes;
	*entry=(gui_text_editor_history_entry){0};
	return 0;
}

int gui_text_editor_undo(gui_text_editor*editor){
	gui_text_editor_history_entry*entry;
	if(!editor){errno=EINVAL;return -1;}
	if(!editor->history.index)return 0;
	entry=&editor->history.entries[editor->history.index-1];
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
	entry=&editor->history.entries[editor->history.index];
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
