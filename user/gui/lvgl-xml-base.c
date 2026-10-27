/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-xml-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdarg.h>
#include<stdlib.h>
#include<string.h>

int xml_fail(
	aux_lv_xml_doc*doc,const char*path,unsigned line,int error,
	const char*format,...
){
	va_list args;
	errno=error;
	if(!doc||!doc->diag)return -1;
	doc->diag->error=error;
	doc->diag->line=line;
	doc->diag->column=0;
	snprintf(doc->diag->path,sizeof(doc->diag->path),"%s",path?path:"<xml>");
	va_start(args,format);
	vsnprintf(doc->diag->message,sizeof(doc->diag->message),format,args);
	va_end(args);
	return -1;
}

const char*xml_attr(const char*name,const char**attrs){
	for(size_t index=0;attrs&&attrs[index];index+=2)
		if(!strcmp(attrs[index],name))return attrs[index+1];
	return NULL;
}

const char*xml_value(const aux_lv_xml_doc*doc,const char*value){
	if(!value)return NULL;
	if(value[0]=='$'){ errno=ENOTSUP;return NULL; }
	if(value[0]!='#')return value;
	/* A leading # is a constant only when that name is declared; otherwise
	 * it is a literal color such as #00aa00, as in upstream LVGL XML.
	 */
	for(xml_const*item=doc?doc->consts:NULL;item;item=item->next)
		if(!strcmp(item->name,value+1))return item->value;
	return value;
}

int xml_parse_int(const char*text,int32_t*value){
	char*end;
	long number;
	if(!text||!*text||!value){ errno=EINVAL;return -1; }
	errno=0;
	number=strtol(text,&end,10);
	if(errno||end==text||(*end&&strcmp(end,"px"))||number<INT32_MIN||number>INT32_MAX){
		errno=EINVAL;
		return -1;
	}
	*value=number;
	return 0;
}

int xml_parse_size(const char*text,int32_t*value){
	char*end;
	long number;
	size_t length;
	if(!text||!*text||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"content")){ *value=LV_SIZE_CONTENT;return 0; }
	length=strlen(text);
	if(text[length-1]=='%'){
		errno=0;number=strtol(text,&end,10);
		if(errno||end!=text+length-1||number< -100000||number>100000){
			errno=EINVAL;return -1;
		}
		*value=LV_PCT(number);
		return 0;
	}
	return xml_parse_int(text,value);
}

int xml_parse_bool(const char*text,bool*value){
	if(!text||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"true")||!strcmp(text,"1")){ *value=true;return 0; }
	if(!strcmp(text,"false")||!strcmp(text,"0")){ *value=false;return 0; }
	errno=EINVAL;
	return -1;
}

int xml_parse_opa(const char*text,lv_opa_t*value){
	char*end;
	unsigned long number;
	if(!text||!text[0]||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"transparent")){ *value=LV_OPA_TRANSP;return 0; }
	if(!strcmp(text,"cover")){ *value=LV_OPA_COVER;return 0; }
	errno=0;
	number=strtoul(text,&end,10);
	if(errno||end==text){ errno=EINVAL;return -1; }
	if(*end=='%'){
		if(end[1]||number>100U){ errno=EINVAL;return -1; }
		*value=(lv_opa_t)((number*255U+50U)/100U);
		return 0;
	}
	if(*end||number>LV_OPA_COVER){ errno=EINVAL;return -1; }
	*value=(lv_opa_t)number;
	return 0;
}

int xml_parse_color(const char*text,lv_color_t*color){
	char buffer[16];
	char*end;
	unsigned long number;
	size_t length;
	if(!text||!color){ errno=EINVAL;return -1; }
	if(*text=='#')text++;
	else if(text[0]=='0'&&(text[1]=='x'||text[1]=='X'))text+=2;
	length=strlen(text);
	if((length!=3&&length!=6)||length>=sizeof(buffer)){ errno=EINVAL;return -1; }
	memcpy(buffer,text,length+1);
	errno=0;
	number=strtoul(buffer,&end,16);
	if(errno||end!=buffer+length||number>0xffffffU){ errno=EINVAL;return -1; }
	*color=length==3?lv_color_hex3(number):lv_color_hex(number);
	return 0;
}

int xml_parse_align(const char*text,lv_align_t*value){
	static const struct{const char*name;lv_align_t value;}values[]={
		{"top_left",LV_ALIGN_TOP_LEFT},{"top_mid",LV_ALIGN_TOP_MID},
		{"top_right",LV_ALIGN_TOP_RIGHT},{"bottom_left",LV_ALIGN_BOTTOM_LEFT},
		{"bottom_mid",LV_ALIGN_BOTTOM_MID},{"bottom_right",LV_ALIGN_BOTTOM_RIGHT},
		{"left_mid",LV_ALIGN_LEFT_MID},{"right_mid",LV_ALIGN_RIGHT_MID},
		{"center",LV_ALIGN_CENTER},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name)){ *value=values[index].value;return 0; }
	errno=EINVAL;
	return -1;
}

int xml_parse_text_align(const char*text,lv_text_align_t*value){
	if(!text||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"auto"))*value=LV_TEXT_ALIGN_AUTO;
	else if(!strcmp(text,"left"))*value=LV_TEXT_ALIGN_LEFT;
	else if(!strcmp(text,"center"))*value=LV_TEXT_ALIGN_CENTER;
	else if(!strcmp(text,"right"))*value=LV_TEXT_ALIGN_RIGHT;
	else{ errno=EINVAL;return -1; }
	return 0;
}

int xml_parse_border_side(const char*text,lv_border_side_t*value){
	if(!text||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"none"))*value=LV_BORDER_SIDE_NONE;
	else if(!strcmp(text,"top"))*value=LV_BORDER_SIDE_TOP;
	else if(!strcmp(text,"bottom"))*value=LV_BORDER_SIDE_BOTTOM;
	else if(!strcmp(text,"left"))*value=LV_BORDER_SIDE_LEFT;
	else if(!strcmp(text,"right"))*value=LV_BORDER_SIDE_RIGHT;
	else if(!strcmp(text,"full"))*value=LV_BORDER_SIDE_FULL;
	else{ errno=EINVAL;return -1; }
	return 0;
}

int xml_parse_flex_flow(const char*text,lv_flex_flow_t*value){
	static const struct{const char*name;lv_flex_flow_t value;}values[]={
		{"row",LV_FLEX_FLOW_ROW},{"row_wrap",LV_FLEX_FLOW_ROW_WRAP},
		{"row_reverse",LV_FLEX_FLOW_ROW_REVERSE},
		{"row_wrap_reverse",LV_FLEX_FLOW_ROW_WRAP_REVERSE},
		{"column",LV_FLEX_FLOW_COLUMN},{"column_wrap",LV_FLEX_FLOW_COLUMN_WRAP},
		{"column_reverse",LV_FLEX_FLOW_COLUMN_REVERSE},
		{"column_wrap_reverse",LV_FLEX_FLOW_COLUMN_WRAP_REVERSE},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name)){ *value=values[index].value;return 0; }
	errno=EINVAL;
	return -1;
}

int xml_parse_flex_align(const char*text,lv_flex_align_t*value){
	static const struct{const char*name;lv_flex_align_t value;}values[]={
		{"start",LV_FLEX_ALIGN_START},{"end",LV_FLEX_ALIGN_END},
		{"center",LV_FLEX_ALIGN_CENTER},{"space_evenly",LV_FLEX_ALIGN_SPACE_EVENLY},
		{"space_around",LV_FLEX_ALIGN_SPACE_AROUND},
		{"space_between",LV_FLEX_ALIGN_SPACE_BETWEEN},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name)){ *value=values[index].value;return 0; }
	errno=EINVAL;
	return -1;
}

int xml_parse_layout(const char*text,uint32_t*value){
	if(!text||!value){ errno=EINVAL;return -1; }
	if(!strcmp(text,"none"))*value=LV_LAYOUT_NONE;
	else if(!strcmp(text,"flex"))*value=LV_LAYOUT_FLEX;
	else if(!strcmp(text,"grid"))*value=LV_LAYOUT_GRID;
	else{ errno=EINVAL;return -1; }
	return 0;
}

lv_state_t xml_parse_state(const char*text){
	static const struct{const char*name;lv_state_t value;}values[]={
		{"default",LV_STATE_DEFAULT},{"pressed",LV_STATE_PRESSED},
		{"checked",LV_STATE_CHECKED},{"scrolled",LV_STATE_SCROLLED},
		{"focused",LV_STATE_FOCUSED},{"focus_key",LV_STATE_FOCUS_KEY},
		{"edited",LV_STATE_EDITED},{"hovered",LV_STATE_HOVERED},
		{"disabled",LV_STATE_DISABLED},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name))return values[index].value;
	return 0;
}

lv_part_t xml_parse_part(const char*text){
	static const struct{const char*name;lv_part_t value;}values[]={
		{"main",LV_PART_MAIN},{"scrollbar",LV_PART_SCROLLBAR},
		{"indicator",LV_PART_INDICATOR},{"knob",LV_PART_KNOB},
		{"selected",LV_PART_SELECTED},{"items",LV_PART_ITEMS},
		{"cursor",LV_PART_CURSOR},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name))return values[index].value;
	return 0;
}

lv_event_code_t xml_event_code(const char*text){
	static const struct{const char*name;lv_event_code_t value;}values[]={
		{"all",LV_EVENT_ALL},{"pressed",LV_EVENT_PRESSED},
		{"pressing",LV_EVENT_PRESSING},{"press_lost",LV_EVENT_PRESS_LOST},
		{"short_clicked",LV_EVENT_SHORT_CLICKED},
		{"long_pressed",LV_EVENT_LONG_PRESSED},
		{"long_pressed_repeat",LV_EVENT_LONG_PRESSED_REPEAT},
		{"clicked",LV_EVENT_CLICKED},{"released",LV_EVENT_RELEASED},
		{"value_changed",LV_EVENT_VALUE_CHANGED},{"ready",LV_EVENT_READY},
		{"cancel",LV_EVENT_CANCEL},{"focused",LV_EVENT_FOCUSED},
		{"defocused",LV_EVENT_DEFOCUSED},{"key",LV_EVENT_KEY},
	};
	for(size_t index=0;text&&index<sizeof(values)/sizeof(values[0]);index++)
		if(!strcmp(text,values[index].name))return values[index].value;
	return LV_EVENT_LAST;
}

xml_style*xml_style_find(const aux_lv_xml_doc*doc,const char*name){
	for(xml_style*item=doc->styles;item;item=item->next)
		if(!strcmp(item->name,name))return item;
	return NULL;
}

xml_subject*xml_subject_find(const aux_lv_xml_doc*doc,const char*name){
	for(xml_subject*item=doc->subjects;item;item=item->next)
		if(!strcmp(item->name,name))return item;
	return NULL;
}
