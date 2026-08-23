/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>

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

static int text_editor_query_set(
	gui_text_editor*editor,const char*query,size_t length
){
	if(!length){errno=EINVAL;return -1;}
	if(length>=sizeof(editor->find_text)){errno=ENAMETOOLONG;return -1;}
	if(text_editor_utf8_validate(query,length)<0)return -1;
	memmove(editor->find_text,query,length);
	editor->find_text[length]='\0';
	return 0;
}

int gui_text_editor_find(
	gui_text_editor*editor,const char*query,size_t length,bool wrap
){
	size_t offset,start;
	char status[GUI_TEXT_EDITOR_STATUS_MAX];
	if(!editor||(!query&&length)){errno=EINVAL;return -1;}
	if(text_editor_query_set(editor,query,length)<0)return -1;
	start=editor->document.cursor;
	offset=text_editor_find_range(
		editor,query,length,start,editor->document.length
	);
	if(offset==SIZE_MAX&&wrap&&start)
		offset=text_editor_find_range(editor,query,length,0,start);
	if(offset==SIZE_MAX){
		snprintf(status,sizeof(status),"No match for %.140s",editor->find_text);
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
	if(replacement_length>=sizeof(editor->replace_text)){
		errno=ENAMETOOLONG;
		return -1;
	}
	if(text_editor_utf8_validate(replacement,replacement_length)<0)return -1;
	if(text_editor_query_set(editor,query,query_length)<0)return -1;
	memmove(editor->replace_text,replacement,replacement_length);
	editor->replace_text[replacement_length]='\0';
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
	if(text_editor_query_set(editor,query,query_length)<0)return -1;
	if(replacement_length>=sizeof(editor->replace_text)){
		errno=ENAMETOOLONG;
		return -1;
	}
	if(text_editor_utf8_validate(replacement,replacement_length)<0)return -1;
	memmove(editor->replace_text,replacement,replacement_length);
	editor->replace_text[replacement_length]='\0';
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
