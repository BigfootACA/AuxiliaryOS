/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define TEXT_EDITOR_PROMPT_INITIAL_CAPACITY 256U

static int text_editor_prompt_reserve(gui_text_editor*editor,size_t length){
	char*buffer;
	size_t capacity,required;
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	required=length+1U;
	if(required<=editor->prompt.capacity)return 0;
	capacity=editor->prompt.capacity?:TEXT_EDITOR_PROMPT_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>(GUI_TEXT_EDITOR_DOCUMENT_MAX+1U)/2U){
			capacity=GUI_TEXT_EDITOR_DOCUMENT_MAX+1U;
			break;
		}
		capacity*=2U;
	}
	if(!(buffer=realloc(editor->prompt.text,capacity))){errno=ENOMEM;return -1;}
	editor->prompt.text=buffer,editor->prompt.capacity=capacity;
	return 0;
}

static bool text_editor_prompt_source_overlaps(
	const gui_text_editor*editor,const char*text,size_t length
){
	uintptr_t source,source_end,buffer,buffer_end;
	if(!length||!editor->prompt.text)return false;
	source=(uintptr_t)text,buffer=(uintptr_t)editor->prompt.text;
	source_end=length>UINTPTR_MAX-source?UINTPTR_MAX:source+length;
	buffer_end=editor->prompt.length+1U>UINTPTR_MAX-buffer?
		UINTPTR_MAX:buffer+editor->prompt.length+1U;
	return source<buffer_end&&buffer<source_end;
}

int text_editor_prompt_set(gui_text_editor*editor,const char*text,size_t length){
	if(!editor||(!text&&length)){errno=EINVAL;return -1;}
	if(text_editor_prompt_reserve(editor,length)<0)return -1;
	return gui_text_edit_set_text(&editor->prompt,text?:"",length);
}

int text_editor_prompt_insert(gui_text_editor*editor,const char*text,size_t length){
	char*copy=NULL;
	size_t start,end,new_length;
	int result;
	if(!editor||(!text&&length)){errno=EINVAL;return -1;}
	if(gui_text_edit_selection(&editor->prompt,&start,&end)<0)return -1;
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX-(editor->prompt.length-(end-start))){
		errno=EFBIG;
		return -1;
	}
	new_length=editor->prompt.length-(end-start)+length;
	if(new_length+1U>editor->prompt.capacity&&
		text_editor_prompt_source_overlaps(editor,text,length)){
		if(!(copy=malloc(length))){errno=ENOMEM;return -1;}
		memcpy(copy,text,length);
		text=copy;
	}
	if(text_editor_prompt_reserve(editor,new_length)<0){free(copy);return -1;}
	result=gui_text_edit_insert(&editor->prompt,text,length);
	free(copy);
	return result;
}

static size_t text_editor_prompt_previous(const char*text,size_t offset){
	if(!offset)return 0;
	offset--;
	while(offset&&((unsigned char)text[offset]&0xc0U)==0x80U)offset--;
	return offset;
}

static size_t text_editor_prompt_next(const char*text,size_t length,size_t offset){
	size_t used;
	uint32_t code;
	if(offset>=length)return length;
	if(gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return offset+1U;
	return offset+used;
}

void text_editor_prompt_view(
	const gui_text_editor*editor,size_t columns,
	size_t*start,size_t*end,size_t*cursor_column
){
	size_t first,last,column=0,shown=0;
	if(!columns)columns=1;
	first=editor->prompt.cursor;
	while(first&&column+1U<columns){
		first=text_editor_prompt_previous(editor->prompt.text,first);
		column++;
	}
	last=first;
	while(last<editor->prompt.length&&shown<columns){
		last=text_editor_prompt_next(editor->prompt.text,editor->prompt.length,last);
		shown++;
	}
	if(start)*start=first;
	if(end)*end=last;
	if(cursor_column)*cursor_column=column;
}
