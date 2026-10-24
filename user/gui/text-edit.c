/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/text-edit.h>
#include<gui/utf8.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>

static int gui_text_validate(const char*text,size_t length){
	size_t offset=0;
	if(!text&&length){errno=EINVAL;return -1;}
	while(offset<length){
		size_t used;
		uint32_t code;
		/* Pasted and opened text is mostly ASCII: only what is not is decoded. */
		if((unsigned char)text[offset]-1U<0x7fU){
			offset++;
			continue;
		}
		if(gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return -1;
		if(!code){errno=EILSEQ;return -1;}
		offset+=used;
	}
	return 0;
}

static bool gui_text_boundary(const gui_text_edit*edit,size_t offset){
	if(!edit||!edit->text||offset>edit->length)return false;
	return offset==0||offset==edit->length||((unsigned char)edit->text[offset]&0xc0)!=0x80;
}

static size_t gui_text_previous(const gui_text_edit*edit,size_t offset){
	if(!offset)return 0;
	offset--;
	while(offset&&((unsigned char)edit->text[offset]&0xc0)==0x80)offset--;
	return offset;
}

static size_t gui_text_next(const gui_text_edit*edit,size_t offset){
	size_t used;
	uint32_t code;
	if(offset>=edit->length)return edit->length;
	if(gui_utf8_decode(edit->text+offset,edit->length-offset,&used,&code)<0)return edit->length;
	return offset+used;
}

static bool gui_text_space(uint32_t code){
	if(code==' '||(code>='\t'&&code<='\r'))return true;
	return code==0x85||code==0xa0||code==0x1680||(code>=0x2000&&code<=0x200a)||
		code==0x2028||code==0x2029||code==0x202f||code==0x205f||code==0x3000;
}

static bool gui_text_word(uint32_t code){
	if(code>=0x80)return !gui_text_space(code);
	return (code>='0'&&code<='9')||(code>='A'&&code<='Z')||
		(code>='a'&&code<='z')||code=='_';
}

static uint32_t gui_text_code_at(const gui_text_edit*edit,size_t offset){
	size_t used;
	uint32_t code=0;
	if(offset<edit->length)
		gui_utf8_decode(edit->text+offset,edit->length-offset,&used,&code);
	return code;
}

int gui_text_edit_init(gui_text_edit*edit,char*buffer,size_t capacity,size_t length){
	if(!edit||!buffer||!capacity||length>=capacity){errno=EINVAL;return -1;}
	if(gui_text_validate(buffer,length)<0)return -1;
	buffer[length]='\0';
	*edit=(gui_text_edit){
		.text=buffer,
		.length=length,
		.capacity=capacity,
		.cursor=length,
		.anchor=length,
	};
	return 0;
}

int gui_text_edit_set_text(gui_text_edit*edit,const char*text,size_t length){
	if(!edit||!edit->text||!edit->capacity||(!text&&length)){errno=EINVAL;return -1;}
	if(length>=edit->capacity){errno=ENOSPC;return -1;}
	if(gui_text_validate(text,length)<0)return -1;
	if(length)memmove(edit->text,text,length);
	edit->text[length]='\0';
	edit->length=length,edit->cursor=length,edit->anchor=length;
	return 0;
}

bool gui_text_edit_has_selection(const gui_text_edit*edit){
	return edit&&edit->cursor!=edit->anchor;
}

int gui_text_edit_selection(const gui_text_edit*edit,size_t*start,size_t*end){
	if(!edit||!start||!end||!gui_text_boundary(edit,edit->cursor)||
		!gui_text_boundary(edit,edit->anchor)){errno=EINVAL;return -1;}
	*start=edit->cursor<edit->anchor?edit->cursor:edit->anchor;
	*end=edit->cursor>edit->anchor?edit->cursor:edit->anchor;
	return 0;
}

int gui_text_edit_set_selection(gui_text_edit*edit,size_t anchor,size_t cursor){
	if(!gui_text_boundary(edit,anchor)||!gui_text_boundary(edit,cursor)){
		errno=EINVAL;
		return -1;
	}
	edit->anchor=anchor,edit->cursor=cursor;
	return 0;
}

static size_t gui_text_previous_word(const gui_text_edit*edit,size_t offset){
	size_t previous;
	while(offset){
		previous=gui_text_previous(edit,offset);
		if(gui_text_word(gui_text_code_at(edit,previous)))break;
		offset=previous;
	}
	while(offset){
		previous=gui_text_previous(edit,offset);
		if(!gui_text_word(gui_text_code_at(edit,previous)))break;
		offset=previous;
	}
	return offset;
}

static size_t gui_text_next_word(const gui_text_edit*edit,size_t offset){
	while(offset<edit->length&&gui_text_word(gui_text_code_at(edit,offset)))
		offset=gui_text_next(edit,offset);
	while(offset<edit->length&&!gui_text_word(gui_text_code_at(edit,offset)))
		offset=gui_text_next(edit,offset);
	return offset;
}

static size_t gui_text_line_start(const gui_text_edit*edit,size_t offset){
	while(offset){
		size_t previous=gui_text_previous(edit,offset);
		if(gui_text_code_at(edit,previous)=='\n')break;
		offset=previous;
	}
	return offset;
}

/* The word under offset, as a long press or a double tap selects it; off a word, nothing. */
int gui_text_edit_select_word(gui_text_edit*edit,size_t offset){
	size_t start=offset,end=offset,previous;
	if(!edit||!gui_text_boundary(edit,offset)){errno=EINVAL;return -1;}
	while(start){
		previous=gui_text_previous(edit,start);
		if(!gui_text_word(gui_text_code_at(edit,previous)))break;
		start=previous;
	}
	while(end<edit->length&&gui_text_word(gui_text_code_at(edit,end)))end=gui_text_next(edit,end);
	edit->anchor=start,edit->cursor=end;
	return start!=end;
}

static size_t gui_text_line_end(const gui_text_edit*edit,size_t offset){
	while(offset<edit->length&&gui_text_code_at(edit,offset)!='\n')
		offset=gui_text_next(edit,offset);
	return offset;
}

int gui_text_edit_move_cursor(gui_text_edit*edit,gui_text_edit_move move,bool extend){
	size_t target,start,end,old;
	if(!edit||!gui_text_boundary(edit,edit->cursor)||!gui_text_boundary(edit,edit->anchor)||
		move>GUI_TEXT_MOVE_DOCUMENT_END){errno=EINVAL;return -1;}
	old=edit->cursor;
	if(!extend&&gui_text_edit_has_selection(edit)&&
		(move==GUI_TEXT_MOVE_PREVIOUS||move==GUI_TEXT_MOVE_PREVIOUS_WORD)){
		gui_text_edit_selection(edit,&start,&end);
		target=start;
	}else if(!extend&&gui_text_edit_has_selection(edit)&&
		(move==GUI_TEXT_MOVE_NEXT||move==GUI_TEXT_MOVE_NEXT_WORD)){
		gui_text_edit_selection(edit,&start,&end);
		target=end;
	}else switch(move){
	case GUI_TEXT_MOVE_PREVIOUS:target=gui_text_previous(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_NEXT:target=gui_text_next(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_PREVIOUS_WORD:target=gui_text_previous_word(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_NEXT_WORD:target=gui_text_next_word(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_LINE_START:target=gui_text_line_start(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_LINE_END:target=gui_text_line_end(edit,edit->cursor);break;
	case GUI_TEXT_MOVE_DOCUMENT_START:target=0;break;
	case GUI_TEXT_MOVE_DOCUMENT_END:target=edit->length;break;
	default:errno=EINVAL;return -1;
	}
	edit->cursor=target;
	if(!extend)edit->anchor=target;
	return old!=target;
}

static int gui_text_edit_replace_selection(gui_text_edit*edit,const char*text,size_t length){
	size_t start,end,removed,new_length;
	if(gui_text_edit_selection(edit,&start,&end)<0)return -1;
	removed=end-start;
	if(length>SIZE_MAX-(edit->length-removed)){errno=EOVERFLOW;return -1;}
	new_length=edit->length-removed+length;
	if(new_length>=edit->capacity){errno=ENOSPC;return -1;}
	memmove(edit->text+start+length,edit->text+end,edit->length-end+1);
	if(length)memmove(edit->text+start,text,length);
	edit->length=new_length,edit->cursor=start+length,edit->anchor=edit->cursor;
	return removed||length;
}

int gui_text_edit_insert(gui_text_edit*edit,const char*text,size_t length){
	uintptr_t source,source_end,buffer,buffer_end;
	if(!edit||!edit->text||(!text&&length)){errno=EINVAL;return -1;}
	if(gui_text_validate(text,length)<0)return -1;
	if(length){
		source=(uintptr_t)text,buffer=(uintptr_t)edit->text;
		source_end=length>UINTPTR_MAX-source?UINTPTR_MAX:source+length;
		buffer_end=edit->length+1>UINTPTR_MAX-buffer?UINTPTR_MAX:buffer+edit->length+1;
		if(source<buffer_end&&buffer<source_end){errno=EINVAL;return -1;}
	}
	return gui_text_edit_replace_selection(edit,text,length);
}

int gui_text_edit_apply_command(gui_text_edit*edit,gui_text_edit_command command){
	size_t start,end;
	if(!edit||command>GUI_TEXT_COMMAND_SELECT_ALL){errno=EINVAL;return -1;}
	if(command==GUI_TEXT_COMMAND_SELECT_ALL){
		bool changed=edit->anchor!=0||edit->cursor!=edit->length;
		edit->anchor=0,edit->cursor=edit->length;
		return changed;
	}
	if(gui_text_edit_selection(edit,&start,&end)<0)return -1;
	if(start==end){
		if(command==GUI_TEXT_COMMAND_BACKSPACE)start=gui_text_previous(edit,start);
		else end=gui_text_next(edit,end);
	}
	if(start==end)return 0;
	edit->anchor=start,edit->cursor=end;
	return gui_text_edit_replace_selection(edit,NULL,0);
}

int gui_text_edit_copy_selection(
	const gui_text_edit*edit,char*output,size_t capacity,size_t*length
){
	size_t start,end,selected;
	if(!length){errno=EINVAL;return -1;}
	if(gui_text_edit_selection(edit,&start,&end)<0)return -1;
	selected=end-start,*length=selected;
	if(!output)return 0;
	if(capacity<=selected){errno=ENOSPC;return -1;}
	if(selected)memcpy(output,edit->text+start,selected);
	output[selected]='\0';
	return 0;
}
