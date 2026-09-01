/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>

#define TEXT_EDITOR_SEARCH_INITIAL_CAPACITY 64U

static int text_editor_utf8_validate(const char*text,size_t length){
	size_t offset=0;
	if(!text&&length){errno=EINVAL;return -1;}
	while(offset<length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return -1;
		if(!code){errno=EILSEQ;return -1;}
		offset+=used;
	}
	return 0;
}

static bool text_editor_boundary(
	const gui_text_editor*editor,size_t offset
){
	return offset==0||offset==editor->document.length||
		((unsigned char)editor->document.text[offset]&0xc0)!=0x80;
}

static bool text_editor_match(
	const gui_text_editor*editor,size_t offset,
	const char*query,size_t query_length
){
	return offset<=editor->document.length&&
		query_length<=editor->document.length-offset&&
		text_editor_boundary(editor,offset)&&
		text_editor_boundary(editor,offset+query_length)&&
		!memcmp(editor->document.text+offset,query,query_length);
}

static size_t text_editor_find_range(
	const gui_text_editor*editor,const char*query,size_t query_length,
	size_t start,size_t end
){
	if(start>end||query_length>end-start)return SIZE_MAX;
	for(size_t offset=start;offset<=end-query_length;offset++)
		if(text_editor_match(editor,offset,query,query_length))return offset;
	return SIZE_MAX;
}

static int text_editor_search_reserve(
	char**storage,size_t*capacity,size_t used,size_t length
){
	char*buffer;
	size_t next,required;
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	required=length+1U;
	if(required<=*capacity)return 0;
	next=*capacity?:TEXT_EDITOR_SEARCH_INITIAL_CAPACITY;
	while(next<required){
		if(next>(GUI_TEXT_EDITOR_DOCUMENT_MAX+1U)/2U){
			next=GUI_TEXT_EDITOR_DOCUMENT_MAX+1U;
			break;
		}
		next*=2U;
	}
	if(!(buffer=malloc(next))){errno=ENOMEM;return -1;}
	if(*storage)memcpy(buffer,*storage,used+1U);
	else buffer[0]=0;
	free(*storage);
	*storage=buffer,*capacity=next;
	return 0;
}

const char*text_editor_find_text(const gui_text_editor*editor){
	return editor&&editor->find_text?editor->find_text:"";
}

const char*text_editor_replace_text(const gui_text_editor*editor){
	return editor&&editor->replace_text?editor->replace_text:"";
}

static int text_editor_validate_find(const char*text,size_t length){
	if(!length){errno=EINVAL;return -1;}
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	return text_editor_utf8_validate(text,length);
}

static int text_editor_validate_replacement(const char*text,size_t length){
	if(length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	return text_editor_utf8_validate(text,length);
}

int text_editor_set_find_text(gui_text_editor*editor,const char*text,size_t length){
	if(!editor||(!text&&length)){errno=EINVAL;return -1;}
	if(text_editor_validate_find(text,length)<0||text_editor_search_reserve(
		&editor->find_text,&editor->find_capacity,editor->find_length,length
	)<0)return -1;
	memmove(editor->find_text,text,length);
	editor->find_text[length]=0,editor->find_length=length;
	return 0;
}

static bool text_editor_search_source_overlaps(
	const char*storage,size_t used,const char*text,size_t length
){
	uintptr_t source,source_end,buffer,buffer_end;
	if(!storage||!length)return false;
	source=(uintptr_t)text,buffer=(uintptr_t)storage;
	source_end=length>UINTPTR_MAX-source?UINTPTR_MAX:source+length;
	buffer_end=used+1U>UINTPTR_MAX-buffer?UINTPTR_MAX:buffer+used+1U;
	return source<buffer_end&&buffer<source_end;
}

static int text_editor_set_search_texts(
	gui_text_editor*editor,const char*query,size_t query_length,
	const char*replacement,size_t replacement_length
){
	char*query_copy=NULL,*replacement_copy=NULL;
	int result=-1;
	if(text_editor_validate_find(query,query_length)<0||
		text_editor_validate_replacement(replacement,replacement_length)<0)return -1;
	if(text_editor_search_source_overlaps(
		editor->find_text,editor->find_length,query,query_length
	)||text_editor_search_source_overlaps(
		editor->replace_text,editor->replace_length,query,query_length
	)){
		if(!(query_copy=malloc(query_length))){errno=ENOMEM;return -1;}
		memcpy(query_copy,query,query_length),query=query_copy;
	}
	if(text_editor_search_source_overlaps(
		editor->find_text,editor->find_length,replacement,replacement_length
	)||text_editor_search_source_overlaps(
		editor->replace_text,editor->replace_length,replacement,replacement_length
	)){
		if(!(replacement_copy=malloc(replacement_length))){errno=ENOMEM;goto out;}
		memcpy(replacement_copy,replacement,replacement_length);
		replacement=replacement_copy;
	}
	if(
		text_editor_search_reserve(
			&editor->find_text,&editor->find_capacity,
			editor->find_length,query_length
		)<0||text_editor_search_reserve(
			&editor->replace_text,&editor->replace_capacity,
			editor->replace_length,replacement_length
		)<0)goto out;
	memmove(editor->find_text,query,query_length);
	editor->find_text[query_length]=0,editor->find_length=query_length;
	if(replacement_length)memmove(editor->replace_text,replacement,replacement_length);
	editor->replace_text[replacement_length]=0;
	editor->replace_length=replacement_length;
	result=0;
out:
	free(query_copy),free(replacement_copy);
	return result;
}

int gui_text_editor_find(
	gui_text_editor*editor,const char*query,size_t length,bool wrap
){
	size_t offset,start;
	char status[GUI_TEXT_EDITOR_STATUS_MAX];
	if(!editor||(!query&&length)){errno=EINVAL;return -1;}
	if(text_editor_set_find_text(editor,query,length)<0)return -1;
	query=text_editor_find_text(editor),length=editor->find_length;
	start=editor->document.cursor;
	offset=text_editor_find_range(
		editor,query,length,start,editor->document.length
	);
	if(offset==SIZE_MAX&&wrap&&start)
		offset=text_editor_find_range(editor,query,length,0,start);
	if(offset==SIZE_MAX){
		snprintf(status,sizeof(status),"No match for %.140s",text_editor_find_text(editor));
		text_editor_set_status(editor,status,ENOENT);
		return 0;
	}
	if(gui_text_edit_set_selection(
		&editor->document,offset,offset+length
	)<0)return -1;
	text_editor_set_status(editor,"Match selected",0);
	return 1;
}

int gui_text_editor_replace_next(
	gui_text_editor*editor,const char*query,size_t query_length,
	const char*replacement,size_t replacement_length,bool wrap
){
	size_t start,end;
	int result;
	if(!editor||(!query&&query_length)||(!replacement&&replacement_length)){
		errno=EINVAL;
		return -1;
	}
	if(text_editor_set_search_texts(
		editor,query,query_length,replacement,replacement_length
	)<0)return -1;
	query=text_editor_find_text(editor),query_length=editor->find_length;
	replacement=text_editor_replace_text(editor);
	replacement_length=editor->replace_length;
	if(gui_text_edit_selection(&editor->document,&start,&end)<0)return -1;
	if(end-start!=query_length||memcmp(
		editor->document.text+start,query,query_length
	)){
		result=gui_text_editor_find(editor,query,query_length,wrap);
		if(result<=0)return result;
		if(gui_text_edit_selection(&editor->document,&start,&end)<0)return -1;
	}
	result=text_editor_replace_range(
		editor,start,end,replacement,replacement_length,true
	);
	if(result>=0)text_editor_set_status(editor,"Replaced match",0);
	return result<0?result:1;
}

int gui_text_editor_replace_all(
	gui_text_editor*editor,const char*query,size_t query_length,
	const char*replacement,size_t replacement_length,size_t*count
){
	char*output;
	size_t matches=0,offset=0,new_length,write_offset=0;
	if(!editor||!count||(!query&&query_length)||
		(!replacement&&replacement_length)){errno=EINVAL;return -1;}
	*count=0;
	if(text_editor_set_search_texts(
		editor,query,query_length,replacement,replacement_length
	)<0)return -1;
	query=text_editor_find_text(editor),query_length=editor->find_length;
	replacement=text_editor_replace_text(editor);
	replacement_length=editor->replace_length;
	while(offset<editor->document.length){
		if(text_editor_match(editor,offset,query,query_length)){
			matches++,offset+=query_length;
		}else offset++;
	}
	if(!matches){text_editor_set_status(editor,"No matches",ENOENT);return 0;}
	if(replacement_length>=query_length){
		size_t growth=replacement_length-query_length;
		if(growth&&matches>(GUI_TEXT_EDITOR_DOCUMENT_MAX-editor->document.length)/growth){
			errno=EFBIG;
			return -1;
		}
		new_length=editor->document.length+matches*growth;
	}else new_length=editor->document.length-matches*(query_length-replacement_length);
	if(new_length>GUI_TEXT_EDITOR_DOCUMENT_MAX){errno=EFBIG;return -1;}
	if(!(output=malloc(new_length+1)))return -1;
	for(offset=0;offset<editor->document.length;){
		if(text_editor_match(editor,offset,query,query_length)){
			if(replacement_length)memcpy(
				output+write_offset,replacement,replacement_length
			);
			write_offset+=replacement_length,offset+=query_length;
		}else output[write_offset++]=editor->document.text[offset++];
	}
	output[write_offset]='\0';
	if(text_editor_replace_range(
		editor,0,editor->document.length,output,new_length,true
	)<0){free(output);return -1;}
	free(output);
	*count=matches;
	{
		char status[GUI_TEXT_EDITOR_STATUS_MAX];
		snprintf(status,sizeof(status),"Replaced %zu match%s",matches,matches==1?"":"es");
		text_editor_set_status(editor,status,0);
	}
	return 1;
}
