/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-xml-private.h"
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<ctype.h>
#include<errno.h>
#include<libintl.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define XML_ATTRIBUTE_MAX 128U
#define XML_CONST_MAX 128U
#define XML_STYLE_MAX 128U
#define XML_SUBJECT_MAX 64U
#define XML_TEMPLATE_MAX 32U
#define XML_EVENT_MAX (AUX_LV_XML_OBJECT_MAX*2U)
#define XML_TEMPLATE_EVENT_MAX (AUX_LV_XML_TEMPLATE_OBJECT_MAX*2U)
#define XML_BINDING_MAX (AUX_LV_XML_OBJECT_MAX*2U)
#define XML_STRING_MAX 256U
#define XML_TEXT_MAX 512U
#define XML_PREFLIGHT_NODE_MAX (AUX_LV_XML_OBJECT_MAX*4U)
#define XML_PREFLIGHT_DEPTH_MAX (AUX_LV_XML_DEPTH_MAX+2U)

enum xml_widget_kind{
	XML_WIDGET_OBJ,
	XML_WIDGET_BUTTON,
	XML_WIDGET_LABEL,
	XML_WIDGET_SLIDER,
	XML_WIDGET_BAR,
	XML_WIDGET_ARC,
	XML_WIDGET_CHECKBOX,
	XML_WIDGET_TEXTAREA,
	XML_WIDGET_SWITCH,
	XML_WIDGET_DROPDOWN,
	XML_WIDGET_ROLLER,
	XML_WIDGET_SPINNER,
	XML_WIDGET_IMAGE,
	XML_WIDGET_CANVAS,
	XML_WIDGET_M3_APP_BAR,
	XML_WIDGET_M3_PAGE,
	XML_WIDGET_M3_CARD,
	XML_WIDGET_M3_LIST,
	XML_WIDGET_M3_LIST_ITEM,
	XML_WIDGET_M3_BUTTON,
	XML_WIDGET_M3_TEXT_FIELD,
	XML_WIDGET_M3_CHIP,
	XML_WIDGET_M3_SECTION,
	XML_WIDGET_M3_DIVIDER,
	XML_WIDGET_M3_FAB,
	XML_WIDGET_M3_PROGRESS_LINEAR,
	XML_WIDGET_M3_PROGRESS_CIRCULAR,
	XML_WIDGET_CUSTOM,
};

#define XML_CUSTOM_WIDGET_MAX 32U
typedef struct xml_custom_widget {
	char tag[AUX_LV_XML_NAME_MAX];
	aux_lv_xml_widget_factory factory;
	void *opaque;
	bool used;
} xml_custom_widget;

static xml_custom_widget xml_custom_widgets[XML_CUSTOM_WIDGET_MAX];

static const xml_custom_widget *xml_custom_find(const char *tag)
{
	if (!tag || !tag[0])
		return NULL;
	for (size_t i = 0; i < XML_CUSTOM_WIDGET_MAX; i++) {
		if (xml_custom_widgets[i].used &&
		    !strcmp(xml_custom_widgets[i].tag, tag))
			return &xml_custom_widgets[i];
	}
	return NULL;
}

int aux_lv_xml_register_widget(
	const char *tag, aux_lv_xml_widget_factory factory, void *opaque
)
{
	size_t free_idx = XML_CUSTOM_WIDGET_MAX;

	if (!tag || !tag[0] || !factory ||
	    strlen(tag) >= AUX_LV_XML_NAME_MAX) {
		errno = EINVAL;
		return -1;
	}
	for (size_t i = 0; i < XML_CUSTOM_WIDGET_MAX; i++) {
		if (xml_custom_widgets[i].used &&
		    !strcmp(xml_custom_widgets[i].tag, tag)) {
			xml_custom_widgets[i].factory = factory;
			xml_custom_widgets[i].opaque = opaque;
			return 0;
		}
		if (!xml_custom_widgets[i].used &&
		    free_idx == XML_CUSTOM_WIDGET_MAX)
			free_idx = i;
	}
	if (free_idx >= XML_CUSTOM_WIDGET_MAX) {
		errno = ENOSPC;
		return -1;
	}
	snprintf(xml_custom_widgets[free_idx].tag,
		 sizeof(xml_custom_widgets[free_idx].tag), "%s", tag);
	xml_custom_widgets[free_idx].factory = factory;
	xml_custom_widgets[free_idx].opaque = opaque;
	xml_custom_widgets[free_idx].used = true;
	return 0;
}

void aux_lv_xml_unregister_widget(const char *tag)
{
	if (!tag || !tag[0])
		return;
	for (size_t i = 0; i < XML_CUSTOM_WIDGET_MAX; i++) {
		if (xml_custom_widgets[i].used &&
		    !strcmp(xml_custom_widgets[i].tag, tag)) {
			memset(&xml_custom_widgets[i], 0,
			       sizeof(xml_custom_widgets[i]));
			return;
		}
	}
}

typedef struct xml_parser_state{
	aux_lv_xml_doc*doc;
	const char*path;
	bool failed;
	/* A template is being instantiated; its first object becomes the scope. */
	bool instance;
	xml_object*scope;
}xml_parser_state;

static char xml_mxml_error_text[AUX_LV_XML_MESSAGE_MAX];
static bool xml_mxml_error_seen;

static void xml_doc_finalize(aux_lv_xml_doc*doc);

static void xml_mxml_error(const char*message){
	if(xml_mxml_error_seen)return;
	xml_mxml_error_seen=true;
	snprintf(xml_mxml_error_text,sizeof(xml_mxml_error_text),"%s",
		message?message:"XML parser error");
}

static unsigned xml_mxml_line(const char*message){
	const char*line=message?strstr(message,"line "):NULL;
	long value;
	if(!line)return 0;
	value=strtol(line+5,NULL,10);
	return value>0&&value<=UINT_MAX?(unsigned)value:0;
}

static bool xml_name_char(char character){
	unsigned char c=(unsigned char)character;
	return isalnum(c)||c=='_'||c=='-'||c=='.';
}

static int xml_name_dup(const char*text,char**result){
	char*copy;
	if(!text||!result){ errno=EINVAL;return -1; }
	*result=NULL;
	if(!text[0]){ errno=EINVAL;return -1; }
	size_t length=strlen(text);
	if(length>=AUX_LV_XML_NAME_MAX){ errno=E2BIG;return -1; }
	for(size_t index=0;index<length;index++)
		if(!xml_name_char(text[index])){ errno=EINVAL;return -1; }
	if(!(copy=strdup(text)))return -1;
	*result=copy;
	return 0;
}

static int xml_text_dup(const char*text,char**result,size_t maximum){
	char*copy;
	if(!text||!result){ errno=EINVAL;return -1; }
	*result=NULL;
	if(strlen(text)>=maximum){ errno=E2BIG;return -1; }
	if(!(copy=strdup(text)))return -1;
	*result=copy;
	return 0;
}

static bool xml_utf8_valid(const char*value,size_t length){
	for(size_t index=0;index<length;index++){
		unsigned char first=(unsigned char)value[index];
		if(first<0x80)continue;
		if(first>=0xc2&&first<=0xdf){
			if(index+1>=length||(unsigned char)value[index+1]<0x80||
				(unsigned char)value[index+1]>0xbf)return false;
			index++;continue;
		}
		if(first>=0xe0&&first<=0xef){
			if(index+2>=length||(unsigned char)value[index+1]<0x80||
				(unsigned char)value[index+1]>0xbf||
				(unsigned char)value[index+2]<0x80||
				(unsigned char)value[index+2]>0xbf||
				(first==0xe0&&(unsigned char)value[index+1]<0xa0)||
				(first==0xed&&(unsigned char)value[index+1]>=0xa0))return false;
			index+=2;continue;
		}
		if(first>=0xf0&&first<=0xf4){
			if(index+3>=length||(unsigned char)value[index+1]<0x80||
				(unsigned char)value[index+1]>0xbf||
				(unsigned char)value[index+2]<0x80||
				(unsigned char)value[index+2]>0xbf||
				(unsigned char)value[index+3]<0x80||
				(unsigned char)value[index+3]>0xbf||
				(first==0xf0&&(unsigned char)value[index+1]<0x90)||
				(first==0xf4&&(unsigned char)value[index+1]>=0x90))return false;
			index+=3;continue;
		}
		return false;
	}
	return true;
}

static bool xml_prefix(const char*text,size_t length,size_t index,
	const char*prefix,size_t prefix_length){
	return index<=length&&prefix_length<=length-index&&
		!memcmp(text+index,prefix,prefix_length);
}

static bool xml_preflight_name_char(char character);
static bool xml_preflight_name_start(char character);

static bool xml_preflight_control(unsigned char character){
	return character>=' '||character=='\n'||character=='\r'||character=='\t';
}

static bool xml_preflight_range(const char*text,size_t begin,size_t end){
	for(;begin<end;begin++)
		if(!xml_preflight_control((unsigned char)text[begin]))return false;
	return true;
}

static bool xml_preflight_skip_space(
	const char*text,size_t length,size_t*index
){
	while(*index<length&&isspace((unsigned char)text[*index])){
		if(!xml_preflight_control((unsigned char)text[*index]))return false;
		(*index)++;
	}
	return true;
}

static bool xml_preflight_codepoint(unsigned value){
	return value==0x9U||value==0xaU||value==0xdU||
		(value>=0x20U&&value<=0xd7ffU)||
		(value>=0xe000U&&value<=0xfffdU)||
		(value>=0x10000U&&value<=0x10ffffU);
}

static bool xml_preflight_named_entity(
	const char*text,size_t begin,size_t length
){
	return (length==3U&&!memcmp(text+begin,"amp",3U))||
		(length==2U&&(!memcmp(text+begin,"lt",2U)||
			!memcmp(text+begin,"gt",2U)))||
		(length==4U&&(!memcmp(text+begin,"quot",4U)||
			!memcmp(text+begin,"apos",4U)));
}

static bool xml_preflight_entity(const char*text,size_t length,
	size_t begin,size_t*after){
	size_t index=begin+1;
	if(begin>=length||text[begin]!='&'||index>=length)return false;
	if(text[index]=='#'){
		bool hexadecimal=false,have_digit=false;
		unsigned value=0,base=10;
		index++;
		if(index<length&&text[index]=='x'){
			hexadecimal=true;index++;base=16;
		}
		while(index<length&&text[index]!=';'){
			unsigned char c=(unsigned char)text[index];
			bool valid=hexadecimal?
				((c>='0'&&c<='9')||(c>='a'&&c<='f')||
				 (c>='A'&&c<='F')):
				(c>='0'&&c<='9');
			unsigned digit;
			if(!valid)return false;
				digit=c<='9'?(unsigned)(c-'0'):
				c>='a'?(unsigned)(c-'a'+10):
				(unsigned)(c-'A'+10);
			if(value>(0x10ffffU-digit)/base)return false;
			value=value*base+digit;
			have_digit=true;index++;
		}
		if(!have_digit||index>=length||!xml_preflight_codepoint(value))
			return false;
	}else{
		size_t name_begin=index;
		if(!xml_preflight_name_start(text[index]))return false;
		while(index<length&&xml_preflight_name_char(text[index]))index++;
		if(index>=length||text[index]!=';'||
			!xml_preflight_named_entity(text,name_begin,index-name_begin))
			return false;
	}
	if(after)*after=index+1;
	return true;
}

static bool xml_preflight_node(unsigned*nodes){
	return ++*nodes<=XML_PREFLIGHT_NODE_MAX;
}

typedef struct xml_preflight_tag{
	size_t begin,length;
}xml_preflight_tag;

typedef struct xml_preflight_attr{
	size_t begin,length;
}xml_preflight_attr;

static bool xml_preflight_name_char(char character){
	unsigned char c=(unsigned char)character;
	return isalnum(c)||c=='_'||c=='-'||c=='.'||c==':';
}

static bool xml_preflight_name_start(char character){
	unsigned char c=(unsigned char)character;
	return isalpha(c)||c=='_'||c==':';
}

static size_t xml_preflight_name_end(
	const char*text,size_t length,size_t begin
){
	size_t end=begin;
	while(end<length&&xml_preflight_name_char(text[end]))end++;
	return end;
}

static int xml_preflight_special_end(
	const char*text,size_t length,size_t begin
){
	char quote=0;
	unsigned subset=0;
	for(size_t index=begin;index<length;index++){
		char character=text[index];
		if(!xml_preflight_control((unsigned char)character))return -1;
		if(quote){
			if(character==quote)quote=0;
			continue;
		}
		if(character=='"'||character=='\''){quote=character;continue;}
		if(character=='['){subset++;continue;}
		if(character==']'&&subset){subset--;continue;}
		if(character=='>'&&!subset)return (int)(index+1);
	}
	return -1;
}

static int xml_preflight(const char*text,size_t length){
	unsigned depth=0,nodes=0,roots=0;
	xml_preflight_tag tags[XML_PREFLIGHT_DEPTH_MAX+1U];
	for(size_t index=0;index<length;){
		size_t end,begin,name_end,last,attr_end;
		int special_end;
		char quote=0;
		bool closing,self_closing=false;
		bool require_attribute_space=false;
		unsigned attributes=0;
		xml_preflight_attr attr_names[XML_ATTRIBUTE_MAX];
		if((unsigned char)text[index]<' '&&text[index]!='\n'&&
			text[index]!='\r'&&text[index]!='\t')return EINVAL;
		if(text[index]!='<'&&depth==0&&!isspace((unsigned char)text[index]))
			return EINVAL;
		if(text[index]!='<'){
			if(text[index]=='&'){
				size_t after;
				if(!xml_preflight_entity(text,length,index,&after))return EINVAL;
				index=after;continue;
			}
			index++;continue;
		}
		if(xml_prefix(text,length,index,"<!--",4)){
			const char*mark=memmem(text+index+4,length-(index+4),"-->",3);
			if(!mark)return EINVAL;
			if(!xml_preflight_range(text,index+4,(size_t)(mark-text)))
				return EINVAL;
			for(const char*body=text+index+4;body<mark;body++)
				if(body+1<mark&&body[0]=='-'&&body[1]=='-')return EINVAL;
			if(!xml_preflight_node(&nodes))return E2BIG;
			index=(size_t)(mark-text)+3;continue;
		}
		if(xml_prefix(text,length,index,"<![CDATA[",9)){
			const char*mark=memmem(text+index+9,length-(index+9),"]]>",3);
			if(!depth)return EINVAL;
			if(!mark)return EINVAL;
			if(!xml_preflight_range(text,index+9,(size_t)(mark-text)))
				return EINVAL;
			if(!xml_preflight_node(&nodes))return E2BIG;
			index=(size_t)(mark-text)+3;continue;
		}
		if(index+1>=length)return EINVAL;
		if(text[index+1]=='!'){
			if(!depth)return EINVAL;
			if(index+2>=length||text[index+2]=='>'||
				isspace((unsigned char)text[index+2]))return EINVAL;
			if(!xml_preflight_node(&nodes))return E2BIG;
			special_end=xml_preflight_special_end(text,length,index+2);
			if(special_end<0)return EINVAL;
			end=(size_t)special_end;
			index=end;continue;
		}
		if(text[index+1]=='?'){
			if(index+2>=length||!xml_preflight_name_start(text[index+2]))
				return EINVAL;
			const char*mark=memmem(text+index+2,length-(index+2),"?>",2);
			if(!mark)return EINVAL;
			if(!xml_preflight_range(text,index+2,(size_t)(mark-text)))
				return EINVAL;
			if(!xml_preflight_node(&nodes))return E2BIG;
			index=(size_t)(mark-text)+2;continue;
		}
		closing=text[index+1]=='/';
		begin=index+(closing?2U:1U);
		if(begin>=length||isspace((unsigned char)text[begin])||
			text[begin]=='>'||text[begin]=='/')return EINVAL;
		if(!xml_preflight_name_start(text[begin]))return EINVAL;
		name_end=xml_preflight_name_end(text,length,begin);
		if(name_end==begin)return EINVAL;
		if(closing){
			end=name_end;
				if(!xml_preflight_skip_space(text,length,&end))return EINVAL;
			if(end>=length||text[end]!='>'||!depth||
			   tags[depth-1].length!=name_end-begin||
			   memcmp(text+tags[depth-1].begin,text+begin,name_end-begin))
				return EINVAL;
			depth--;index=end+1;continue;
		}
		end=name_end;
		while(end<length){
			size_t before_space=end;
			if(!xml_preflight_skip_space(text,length,&end))return EINVAL;
			if(require_attribute_space&&before_space==end&&
			   end<length&&text[end]!='>'&&text[end]!='/')return EINVAL;
			require_attribute_space=false;
			if(end>=length)return EINVAL;
			if(text[end]=='>')break;
			if(text[end]=='/'){
				end++;
					if(!xml_preflight_skip_space(text,length,&end))return EINVAL;
				if(end>=length||text[end]!='>')return EINVAL;
				break;
			}
			begin=end;
			if(!xml_preflight_name_start(text[begin]))return EINVAL;
			end=xml_preflight_name_end(text,length,begin);
			if(end==begin)return EINVAL;
			attr_end=end;
			if(!xml_preflight_skip_space(text,length,&end))return EINVAL;
			if(end>=length||text[end]!='=')return EINVAL;
			end++;
			if(!xml_preflight_skip_space(text,length,&end))return EINVAL;
			if(end>=length||(text[end]!='"'&&text[end]!='\''))return EINVAL;
			quote=text[end++];
			while(end<length&&text[end]!=quote){
				if(!xml_preflight_control((unsigned char)text[end]))
					return EINVAL;
				if(text[end]=='<')return EINVAL;
				if(text[end]=='&'){
					size_t after;
					if(!xml_preflight_entity(text,length,end,&after))return EINVAL;
					end=after;continue;
				}
				end++;
			}
			if(end>=length)return EINVAL;
			end++;
			require_attribute_space=true;
			for(unsigned other=0;other<attributes;other++)
				if(attr_names[other].length==attr_end-begin&&
					!memcmp(text+attr_names[other].begin,text+begin,
						attr_names[other].length))return EINVAL;
			if(attributes>=XML_ATTRIBUTE_MAX)return E2BIG;
			attr_names[attributes++]=(xml_preflight_attr){
				.begin=begin,.length=attr_end-begin};
		}
		if(end>=length||text[end]!='>')return EINVAL;
		last=end;
		if(closing){
			return EINVAL;
		}else{
			while(last>name_end&&isspace((unsigned char)text[last-1]))last--;
			self_closing=last>name_end&&text[last-1]=='/';
			if(!xml_preflight_node(&nodes))return E2BIG;
			if(!depth&&++roots>1U)return EINVAL;
			if(!self_closing){
				if(++depth>XML_PREFLIGHT_DEPTH_MAX)return E2BIG;
				tags[depth-1]=(xml_preflight_tag){
					.begin=index+(closing?2U:1U),.length=name_end-(index+1)
				};
			}
		}
		index=end+1;
	}
	return depth||roots!=1U?EINVAL:0;
}

static unsigned xml_object_count(const aux_lv_xml_doc*doc){
	unsigned count=0;
	for(const xml_object*item=doc->objects;item;item=item->next)if(!item->scope)count++;
	return count;
}

static unsigned xml_scope_count(const aux_lv_xml_doc*doc,const xml_object*scope){
	unsigned count=0;
	for(const xml_object*item=doc->objects;item;item=item->next)
		if(item->scope==scope&&item->obj)count++;
	return count;
}

static unsigned xml_const_count(const aux_lv_xml_doc*doc){
	unsigned count=0;
	for(const xml_const*item=doc->consts;item;item=item->next)count++;
	return count;
}

static unsigned xml_style_count(const aux_lv_xml_doc*doc){
	unsigned count=0;
	for(const xml_style*item=doc->styles;item;item=item->next)count++;
	return count;
}

static unsigned xml_subject_count(const aux_lv_xml_doc*doc){
	unsigned count=0;
	for(const xml_subject*item=doc->subjects;item;item=item->next)count++;
	return count;
}

/* Each instance of a template has a limit of its own, as it has for objects. */
static bool xml_event_room(const aux_lv_xml_doc*doc,const xml_object*target){
	unsigned count=0;
	for(const xml_event*item=doc->events;item;item=item->next)
		if(item->target->scope==target->scope)count++;
	return count<(target->scope?XML_TEMPLATE_EVENT_MAX:XML_EVENT_MAX);
}

static unsigned xml_binding_count(const aux_lv_xml_doc*doc){
	unsigned count=0;
	for(const xml_binding*item=doc->bindings;item;item=item->next)
		if(!item->target||!item->target->scope)count++;
	return count;
}

/* Names are unique within a template instance and, with no scope, in the view. */
static xml_object*xml_object_find_name(
	const aux_lv_xml_doc*doc,const xml_object*scope,const char*name
){
	for(xml_object*item=doc->objects;item;item=item->next)
		if(item->obj&&item->scope==scope&&item->name&&!strcmp(item->name,name))return item;
	return NULL;
}

static xml_object*xml_object_find_obj(const aux_lv_xml_doc*doc,const lv_obj_t*obj){
	for(xml_object*item=doc->objects;item;item=item->next)
		if(item->obj==obj)return item;
	return NULL;
}

static bool xml_const_exists(const aux_lv_xml_doc*doc,const char*name){
	for(xml_const*item=doc->consts;item;item=item->next)
		if(!strcmp(item->name,name))return true;
	return false;
}

static void xml_object_deleted(lv_event_t*event){
	xml_object*item=lv_event_get_user_data(event);
	aux_lv_xml_doc*doc;
	if(!item)return;
	doc=item->doc;
	if(doc&&doc->root_record==item){
		doc->root=NULL;
		/* Mark the root gone before a closing callback can finalize the doc. */
		item->obj=NULL;
		if(!doc->is_closing){
			doc->is_closing=true;
			if(doc->closing)doc->closing(doc->closing_opaque);
		}
	}
	if(doc)
		for(xml_binding*binding=doc->bindings;binding;binding=binding->next)
			if(binding->target==item){
				binding->target=NULL;
				if(binding->subject){
					if(binding->write&&binding->subject->write_bindings)
						binding->subject->write_bindings--;
					if(!binding->write&&binding->subject->text_bindings){
						binding->subject->text_bindings--;
						if(!binding->subject->text_bindings)
							binding->subject->display_attached=false;
					}
				}
			}
	item->obj=NULL;
	/* External deletion is finalized by aux_lv_xml_close after LVGL returns. */
}

static void xml_tree_delete(mxml_node_t*tree){
	while(tree){
		mxml_node_t*next=mxmlGetNextSibling(tree);
		mxmlDelete(tree);
		tree=next;
	}
}

static void xml_doc_finalize(aux_lv_xml_doc*doc){
	if(!doc||doc->finalizing)return;
	doc->finalizing=true;
	doc->is_closing=true;
	/* Parents before children: a list looks at its rows when it goes. */
	if(doc->root_record&&doc->root_record->obj)lv_obj_delete(doc->root_record->obj);
	for(;;){
		bool found=false;
		for(xml_object*item=doc->objects;item;item=item->next){
			if(!item->obj)continue;
			lv_obj_delete(item->obj);
			found=true;
		}
		if(!found)break;
	}
	doc->root=NULL;
	doc->root_record=NULL;
	while(doc->objects){
		xml_object*item=doc->objects;
		doc->objects=item->next;
		free(item->name);free(item);
	}
	while(doc->consts){
		xml_const*item=doc->consts;
		doc->consts=item->next;
		free(item->name);free(item->value);free(item);
	}
	while(doc->styles){
		xml_style*item=doc->styles;
		doc->styles=item->next;
		if(item->initialized)lv_style_reset(&item->style);
		free(item->name);free(item);
	}
	while(doc->subjects){
		xml_subject*item=doc->subjects;
		doc->subjects=item->next;
		if(item->initialized)lv_subject_deinit(&item->subject);
			free(item->buffer);free(item->previous);free(item->fallback);
			free(item->name);free(item);
	}
	while(doc->events){
		xml_event*item=doc->events;
		doc->events=item->next;
		free(item->callback);free(item->trigger);free(item->user_data);free(item);
	}
	while(doc->bindings){
		xml_binding*item=doc->bindings;
		doc->bindings=item->next;
		free(item->format);free(item);
	}
	while(doc->templates){
		xml_template*item=doc->templates;
		doc->templates=item->next;
		free(item->name);free(item);
	}
	xml_tree_delete(doc->tree);
	if(doc->finalized)doc->finalized(doc->finalized_opaque);
	free(doc);
}

static void xml_event_dispatch(lv_event_t*event){
	xml_event*item=lv_event_get_user_data(event);
	xml_object*target;
	aux_lv_xml_doc*doc;
	if(!item||item->busy||!(target=item->target)||!target->obj)return;
	doc=target->doc;
	if(!doc||doc->is_closing||!doc->event)return;
	item->busy=true;
	doc->callback_depth++;
	(void)doc->event(doc->event_opaque,item->callback,target->obj,item->trigger,
		item->user_data);
	doc->callback_depth--;
	item->busy=false;
	if(doc->is_closing&&!doc->callback_depth)xml_doc_finalize(doc);
}

static int xml_parse_kind(const char*name,enum xml_widget_kind*kind){
	if(!strcmp(name,"lv_obj"))*kind=XML_WIDGET_OBJ;
	else if(!strcmp(name,"lv_button"))*kind=XML_WIDGET_BUTTON;
	else if(!strcmp(name,"lv_label"))*kind=XML_WIDGET_LABEL;
	else if(!strcmp(name,"lv_slider"))*kind=XML_WIDGET_SLIDER;
	else if(!strcmp(name,"lv_bar"))*kind=XML_WIDGET_BAR;
	else if(!strcmp(name,"lv_arc"))*kind=XML_WIDGET_ARC;
	else if(!strcmp(name,"lv_checkbox"))*kind=XML_WIDGET_CHECKBOX;
	else if (!strcmp(name, "lv_textarea"))
		*kind = XML_WIDGET_TEXTAREA;
	else if (!strcmp(name, "lv_switch"))
		*kind = XML_WIDGET_SWITCH;
	else if (!strcmp(name, "lv_dropdown"))
		*kind = XML_WIDGET_DROPDOWN;
	else if (!strcmp(name, "lv_roller"))
		*kind = XML_WIDGET_ROLLER;
	else if (!strcmp(name, "lv_spinner"))
		*kind = XML_WIDGET_SPINNER;
	else if (!strcmp(name, "lv_image"))
		*kind = XML_WIDGET_IMAGE;
	else if (!strcmp(name, "lv_canvas"))
		*kind = XML_WIDGET_CANVAS;
	else if (!strcmp(name, "m3_app_bar"))
		*kind = XML_WIDGET_M3_APP_BAR;
	else if (!strcmp(name, "m3_page"))
		*kind = XML_WIDGET_M3_PAGE;
	else if (!strcmp(name, "m3_card"))
		*kind = XML_WIDGET_M3_CARD;
	else if (!strcmp(name, "m3_list"))
		*kind = XML_WIDGET_M3_LIST;
	else if (!strcmp(name, "m3_list_item"))
		*kind = XML_WIDGET_M3_LIST_ITEM;
	else if (!strcmp(name, "m3_button"))
		*kind = XML_WIDGET_M3_BUTTON;
	else if (!strcmp(name, "m3_text_field"))
		*kind = XML_WIDGET_M3_TEXT_FIELD;
	else if (!strcmp(name, "m3_chip"))
		*kind = XML_WIDGET_M3_CHIP;
	else if (!strcmp(name, "m3_section"))
		*kind = XML_WIDGET_M3_SECTION;
	else if (!strcmp(name, "m3_divider"))
		*kind = XML_WIDGET_M3_DIVIDER;
	else if (!strcmp(name, "m3_fab"))
		*kind = XML_WIDGET_M3_FAB;
	else if (!strcmp(name, "m3_progress_linear"))
		*kind = XML_WIDGET_M3_PROGRESS_LINEAR;
	else if (!strcmp(name, "m3_progress_circular"))
		*kind = XML_WIDGET_M3_PROGRESS_CIRCULAR;
	else if (xml_custom_find(name))
		*kind = XML_WIDGET_CUSTOM;
	else{ errno=ENOTSUP;return -1; }
	return 0;
}

static aux_m3_button_kind xml_parse_m3_button_kind(const char *kind)
{
	if (!kind || !strcmp(kind, "filled"))
		return AUX_M3_BUTTON_FILLED;
	if (!strcmp(kind, "tonal"))
		return AUX_M3_BUTTON_TONAL;
	if (!strcmp(kind, "outlined"))
		return AUX_M3_BUTTON_OUTLINED;
	if (!strcmp(kind, "text"))
		return AUX_M3_BUTTON_TEXT;
	if (!strcmp(kind, "elevated"))
		return AUX_M3_BUTTON_ELEVATED;
	if (!strcmp(kind, "icon"))
		return AUX_M3_BUTTON_ICON;
	if (!strcmp(kind, "error"))
		return AUX_M3_BUTTON_ERROR;
	return AUX_M3_BUTTON_FILLED;
}

static aux_m3_card_kind xml_parse_m3_card_kind(const char *kind)
{
	if (!kind || !strcmp(kind, "filled"))
		return AUX_M3_CARD_FILLED;
	if (!strcmp(kind, "outlined"))
		return AUX_M3_CARD_OUTLINED;
	if (!strcmp(kind, "elevated"))
		return AUX_M3_CARD_ELEVATED;
	return AUX_M3_CARD_FILLED;
}

static const char *xml_attr_value(const aux_lv_xml_doc *doc,
	const char *name,const char *text)
{
	const char *value=xml_value(doc,text);
	static const char *const translated[]={
		"title","label","headline","supporting","placeholder","text",
	};
	/* The empty message is the header of the catalog. */
	if(!value||!value[0])return value;
	for(size_t i=0;i<sizeof(translated)/sizeof(*translated);i++)
		if(!strcmp(name,translated[i]))return gettext(value);
	return value;
}

static bool xml_is_app_bar(const aux_lv_xml_doc *doc, const lv_obj_t *obj)
{
	const xml_object *item = doc ? xml_object_find_obj(doc, obj) : NULL;

	return item && item->kind == XML_WIDGET_M3_APP_BAR;
}

static lv_obj_t *xml_widget_create_node(
	enum xml_widget_kind kind, const char *tag, lv_obj_t *parent,
	const aux_lv_xml_doc *doc, mxml_node_t *node
)
{
	const char *a = NULL, *b = NULL, *c = NULL;

	switch(kind){
	case XML_WIDGET_OBJ:return lv_obj_create(parent);
	case XML_WIDGET_BUTTON:return lv_button_create(parent);
	case XML_WIDGET_LABEL:return lv_label_create(parent);
	case XML_WIDGET_SLIDER:return lv_slider_create(parent);
	case XML_WIDGET_BAR:return lv_bar_create(parent);
	case XML_WIDGET_ARC:return lv_arc_create(parent);
	case XML_WIDGET_CHECKBOX:return lv_checkbox_create(parent);
	case XML_WIDGET_TEXTAREA: return lv_textarea_create(parent);
	case XML_WIDGET_SWITCH: return lv_switch_create(parent);
	case XML_WIDGET_DROPDOWN: return lv_dropdown_create(parent);
	case XML_WIDGET_ROLLER: return lv_roller_create(parent);
	case XML_WIDGET_SPINNER: return lv_spinner_create(parent);
	case XML_WIDGET_IMAGE: return lv_image_create(parent);
	case XML_WIDGET_CANVAS: return lv_canvas_create(parent);
	case XML_WIDGET_M3_APP_BAR:
		if (node) {
			a = mxmlElementGetAttr(node, "navigation_icon");
			b = mxmlElementGetAttr(node, "title");
			if (a && doc)
				a = xml_value(doc, a);
			if (b && doc)
				b = xml_attr_value(doc, "title", b);
		}
		return aux_m3_app_bar(parent, a, b ? b : "");
	case XML_WIDGET_M3_PAGE:
		return aux_m3_page(parent);
	case XML_WIDGET_M3_CARD:
		if (node) {
			a = mxmlElementGetAttr(node, "kind");
			if (a && doc)
				a = xml_value(doc, a);
		}
		return aux_m3_card(parent, xml_parse_m3_card_kind(a));
	case XML_WIDGET_M3_LIST:
		return aux_m3_list(parent);
	case XML_WIDGET_M3_LIST_ITEM:
		if (node) {
			a = mxmlElementGetAttr(node, "icon");
			b = mxmlElementGetAttr(node, "headline");
			c = mxmlElementGetAttr(node, "supporting");
			if (a && doc)
				a = xml_value(doc, a);
			if (b && doc)
				b = xml_attr_value(doc, "headline", b);
			if (c && doc)
				c = xml_attr_value(doc, "supporting", c);
		}
		return aux_m3_list_item(parent, a, b ? b : "", c);
	case XML_WIDGET_M3_BUTTON:
		if (node) {
			a = mxmlElementGetAttr(node, "kind");
			b = mxmlElementGetAttr(node, "icon");
			c = mxmlElementGetAttr(node, "label");
			if (a && doc)
				a = xml_value(doc, a);
			if (b && doc)
				b = xml_value(doc, b);
			if (c && doc)
				c = xml_attr_value(doc, "label", c);
		} else {
			/* The script that made it sets its text. */
			c = "";
		}
		if (xml_is_app_bar(doc, parent)) {
			lv_obj_t *action = aux_m3_app_bar_action_kind(
				parent, xml_parse_m3_button_kind(a), b, c
			);

			/* An icon shows no label, but the overflow menu does. */
			if (action && c && c[0] &&
			    xml_parse_m3_button_kind(a) == AUX_M3_BUTTON_ICON)
				(void)aux_lv_set_accessible_name(action, c);
			return action;
		}
		return aux_m3_button(parent, xml_parse_m3_button_kind(a),
				     b, c);
	case XML_WIDGET_M3_TEXT_FIELD:
		if (node) {
			a = mxmlElementGetAttr(node, "label");
			b = mxmlElementGetAttr(node, "placeholder");
			if (a && doc)
				a = xml_attr_value(doc, "label", a);
			if (b && doc)
				b = xml_attr_value(doc, "placeholder", b);
		}
		return aux_m3_text_field(parent, a ? a : "", b ? b : "");
	case XML_WIDGET_M3_CHIP:
		if (node) {
			a = mxmlElementGetAttr(node, "icon");
			b = mxmlElementGetAttr(node, "label");
			c = mxmlElementGetAttr(node, "checkable");
			if (a && doc)
				a = xml_value(doc, a);
			if (b && doc)
				b = xml_attr_value(doc, "label", b);
			if (c && doc)
				c = xml_value(doc, c);
		}
		return aux_m3_chip(parent, a, b ? b : "",
				   c && !strcmp(c, "true"));
	case XML_WIDGET_M3_SECTION:
		if (node) {
			a = mxmlElementGetAttr(node, "title");
			if (a && doc)
				a = xml_attr_value(doc, "title", a);
		}
		return aux_m3_section(parent, a ? a : "");
	case XML_WIDGET_M3_DIVIDER:
		return aux_m3_divider(parent);
	case XML_WIDGET_M3_FAB:
		if (node) {
			a = mxmlElementGetAttr(node, "icon");
			b = mxmlElementGetAttr(node, "label");
			if (a && doc)
				a = xml_value(doc, a);
			if (b && doc)
				b = xml_attr_value(doc, "label", b);
		}
		return aux_m3_fab(parent, a ? a : LV_SYMBOL_PLUS, b);
	case XML_WIDGET_M3_PROGRESS_LINEAR:
		return aux_m3_progress_linear(parent, 0, 100);
	case XML_WIDGET_M3_PROGRESS_CIRCULAR:
		return aux_m3_progress_circular(parent, 0);
	case XML_WIDGET_CUSTOM: {
		const xml_custom_widget *cw = xml_custom_find(tag);

		if (!cw || !cw->factory) {
			errno = ENOTSUP;
			return NULL;
		}
		return cw->factory(parent, tag, cw->opaque);
	}
	default:errno=EINVAL;return NULL;
	}
}

static int xml_create_object(
	xml_parser_state*state,lv_obj_t*parent,bool view,const char*name,
	enum xml_widget_kind kind, const char *tag, mxml_node_t *node,
	struct xml_object **result
){
	aux_lv_xml_doc*doc=state->doc;
	xml_object*item;
	lv_obj_t*object;
	char*copy=NULL;
	if(result)*result=NULL;
	bool first=state->instance&&!state->scope;
	if(!first&&state->scope?xml_scope_count(doc,state->scope)>=AUX_LV_XML_TEMPLATE_OBJECT_MAX:
		!first&&xml_object_count(doc)>=AUX_LV_XML_OBJECT_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many XML objects");
	if(name&&!first&&xml_object_find_name(doc,state->scope,name))
		return xml_fail(doc,state->path,0,EINVAL,"duplicate object name \"%s\"",name);
	if(name&&xml_name_dup(name,&copy)<0)
		return xml_fail(doc,state->path,0,errno,"invalid object name \"%s\"",name);
	object = xml_widget_create_node(kind, tag, parent, doc, node);
	if (!object) {
		int error=errno?errno:ENOMEM;
		free(copy);
		return xml_fail(doc,state->path,0,error,"cannot create XML object");
	}
	if(!(item=calloc(1,sizeof(*item)))){
		lv_obj_delete(object);free(copy);
		return xml_fail(doc,state->path,0,ENOMEM,"cannot allocate an XML object");
	}
	if(first)state->scope=item;
	*item=(xml_object){
		.doc=doc,.obj=object,.name=copy,.kind=kind,.scope=state->scope,.next=doc->objects
	};
	doc->objects=item;
	lv_obj_add_event_cb(object,xml_object_deleted,LV_EVENT_DELETE,item);
	if(copy&&aux_css_set_name(object,copy)<0){
		int error=errno;
		return xml_fail(doc,state->path,0,error,"cannot set object name \"%s\"",copy);
	}
	if(view){
		doc->root=object;
		doc->root_record=item;
	}
	if(result)*result=item;
	return 0;
}

static int xml_attr_count(mxml_node_t*node){
	int count=mxmlElementGetAttrCount(node);
	return count>0?count:0;
}

/* Accept exactly the listed names in any order. */
static bool xml_attrs_are(mxml_node_t*node,const char*one,const char*two){
	int count=xml_attr_count(node);
	bool seen_one=false,seen_two=false;
	for(int index=0;index<count;index++){
		const char*name=NULL;
		(void)mxmlElementGetAttrByIndex(node,index,&name);
		if(name&&!strcmp(name,one))seen_one=true;
		else if(name&&two&&!strcmp(name,two))seen_two=true;
		else return false;
	}
	return seen_one&&(!two||seen_two)&&count==(two?2:1);
}

static bool xml_attr_is_common(const char*name){
	static const char*const names[]={
		"name","x","y","width","height","align","flex_flow","flex_grow",
		"ext_click_area","hidden","clickable","click_focusable","checkable",
		"scrollable","scroll_elastic","scroll_momentum","scroll_one",
		"scroll_chain_hor","scroll_chain_ver","scroll_chain","scroll_on_focus",
		"scroll_with_arrow","snappable","press_lock","event_bubble",
		"gesture_bubble","adv_hittest","ignore_layout","floating",
		"send_draw_task_events","overflow_visible","flex_in_new_track",
		"checked","focused","focus_key","edited","hovered","pressed",
		"scrolled","disabled","styles","bind_checked","class",
	};
	for(size_t index=0;index<sizeof(names)/sizeof(*names);index++)
		if(!strcmp(name,names[index]))return true;
	return false;
}

static bool xml_attr_is_widget(const char*name,enum xml_widget_kind kind){
	switch(kind){
	case XML_WIDGET_LABEL:
		return !strcmp(name,"text")||!strcmp(name,"long_mode")||
			!strcmp(name,"bind_text");
	case XML_WIDGET_SLIDER:
		return !strcmp(name,"value")||!strcmp(name,"bind_value")||
			!strcmp(name,"start_value")||!strcmp(name,"orientation")||
			!strcmp(name,"mode")||!strcmp(name,"range_min")||
			!strcmp(name,"range_max")||!strcmp(name,"range");
	case XML_WIDGET_BAR:
		return !strcmp(name,"value")||!strcmp(name,"bind_value")||
			!strcmp(name,"start_value")||!strcmp(name,"orientation")||
			!strcmp(name,"mode")||!strcmp(name,"range");
	case XML_WIDGET_ARC:
		return !strcmp(name,"angles")||!strcmp(name,"bg_angles")||
			!strcmp(name,"range")||!strcmp(name,"value")||
			!strcmp(name,"mode")||!strcmp(name,"bind_value");
	case XML_WIDGET_CHECKBOX:
		return !strcmp(name,"text");
	case XML_WIDGET_TEXTAREA:
		return !strcmp(name, "text") || !strcmp(name, "placeholder") ||
			!strcmp(name, "one_line") ||
			!strcmp(name, "password_mode") ||
			!strcmp(name, "max_length");
	case XML_WIDGET_DROPDOWN:
		return !strcmp(name, "options") || !strcmp(name, "selected");
	case XML_WIDGET_ROLLER:
		return !strcmp(name, "options") || !strcmp(name, "selected") ||
			!strcmp(name, "visible_row_count");
	case XML_WIDGET_SPINNER:
		return !strcmp(name, "anim_time") || !strcmp(name, "arc_length");
	case XML_WIDGET_IMAGE:
		return !strcmp(name, "src");
	case XML_WIDGET_M3_APP_BAR:
		return !strcmp(name, "title") ||
			!strcmp(name, "navigation_icon");
	case XML_WIDGET_M3_CARD:
		return !strcmp(name, "kind");
	case XML_WIDGET_M3_LIST_ITEM:
		return !strcmp(name, "icon") || !strcmp(name, "headline") ||
			!strcmp(name, "supporting") || !strcmp(name, "chevron");
	case XML_WIDGET_M3_BUTTON:
		return !strcmp(name, "kind") || !strcmp(name, "icon") ||
			!strcmp(name, "label");
	case XML_WIDGET_M3_TEXT_FIELD:
		return !strcmp(name, "label") || !strcmp(name, "placeholder") ||
			!strcmp(name, "text") || !strcmp(name, "one_line") ||
			!strcmp(name, "password_mode");
	case XML_WIDGET_M3_CHIP:
		return !strcmp(name, "icon") || !strcmp(name, "label") ||
			!strcmp(name, "checkable");
	case XML_WIDGET_M3_SECTION:
		return !strcmp(name, "title");
	case XML_WIDGET_M3_FAB:
		return !strcmp(name, "icon") || !strcmp(name, "label");
	case XML_WIDGET_M3_PROGRESS_LINEAR:
		return !strcmp(name, "value") || !strcmp(name, "max");
	case XML_WIDGET_M3_PROGRESS_CIRCULAR:
		return !strcmp(name, "size");
	default:
		return false;
	}
}

static int xml_validate_attrs(
	xml_parser_state*state,mxml_node_t*node,enum xml_widget_kind kind,bool view
){
	int count=xml_attr_count(node);
	if((unsigned)count>XML_ATTRIBUTE_MAX)
		return xml_fail(state->doc,state->path,0,E2BIG,"too many XML attributes");
	for(int index=0;index<count;index++){
		const char*name=NULL;
		(void)mxmlElementGetAttrByIndex(node,index,&name);
		if(!name||!name[0])
			return xml_fail(state->doc,state->path,0,EINVAL,"empty XML attribute");
		if(!strcmp(name,"extends")){
			if(!view)
				return xml_fail(state->doc,state->path,0,EINVAL,
					"extends is only valid on a view");
			continue;
		}
		if(xml_attr_is_common(name)||xml_attr_is_widget(name,kind))continue;
		if(!strncmp(name,"style_",6))continue;
		if(!strncmp(name,"bind_",5))
			return xml_fail(state->doc,state->path,0,ENOTSUP,
				"unsupported XML binding \"%s\"",name);
		return xml_fail(state->doc,state->path,0,EINVAL,
			"unknown XML attribute \"%s\"",name);
	}
	return 0;
}

static bool xml_text_is_space(const char*text){
	if(!text)return true;
	for(;*text;text++)if(!isspace((unsigned char)*text))return false;
	return true;
}

/* Mini-XML represents comments and processing instructions as elements. */
static bool xml_element_ignored(const char*tag){
	return tag&&(tag[0]=='?'||!strncmp(tag,"!--",3));
}

static xml_binding*xml_add_binding(aux_lv_xml_doc*doc,const char*format){
	xml_binding*item;
	if(xml_binding_count(doc)>=XML_BINDING_MAX){
		errno=E2BIG;
		return NULL;
	}
	if(!(item=calloc(1,sizeof(*item))))return NULL;
	if(format&&!(item->format=strdup(format))){
		free(item);return NULL;
	}
	item->next=doc->bindings;
	doc->bindings=item;
	return item;
}

static int xml_parse_pair(const char*text,int32_t*first,int32_t*second){
	char buffer[80],*save=NULL,*one,*two,*three;
	if(!text||strlen(text)>=sizeof(buffer)){ errno=E2BIG;return -1; }
	memcpy(buffer,text,strlen(text)+1);
	one=strtok_r(buffer," \t\r\n",&save);
	two=strtok_r(NULL," \t\r\n",&save);
	three=strtok_r(NULL," \t\r\n",&save);
	if(!one||!two||three){ errno=EINVAL;return -1; }
	if(xml_parse_int(one,first)<0||xml_parse_int(two,second)<0)return -1;
	return 0;
}

static int xml_parse_value_anim(const char*text,int32_t*value,lv_anim_enable_t*anim){
	char buffer[80],*save=NULL,*one,*two,*three;
	bool enabled=false;
	if(!text||strlen(text)>=sizeof(buffer)){ errno=E2BIG;return -1; }
	memcpy(buffer,text,strlen(text)+1);
	one=strtok_r(buffer," \t\r\n",&save);
	two=strtok_r(NULL," \t\r\n",&save);
	three=strtok_r(NULL," \t\r\n",&save);
	if(!one||three){ errno=EINVAL;return -1; }
	if(xml_parse_int(one,value)<0)return -1;
	if(two&&xml_parse_bool(two,&enabled)<0)return -1;
	*anim=enabled?LV_ANIM_ON:LV_ANIM_OFF;
	return 0;
}

static int xml_parse_long_mode(const char*text,lv_label_long_mode_t*value){
	if(!strcmp(text,"wrap"))*value=LV_LABEL_LONG_WRAP;
	else if(!strcmp(text,"dots"))*value=LV_LABEL_LONG_DOT;
	else if(!strcmp(text,"scroll"))*value=LV_LABEL_LONG_SCROLL;
	else if(!strcmp(text,"scroll_circular"))*value=LV_LABEL_LONG_SCROLL_CIRCULAR;
	else if(!strcmp(text,"clip"))*value=LV_LABEL_LONG_CLIP;
	else{ errno=EINVAL;return -1; }
	return 0;
}

static int xml_parse_bar_mode(const char*text,lv_bar_mode_t*value){
	if(!strcmp(text,"normal"))*value=LV_BAR_MODE_NORMAL;
	else if(!strcmp(text,"symmetrical"))*value=LV_BAR_MODE_SYMMETRICAL;
	else if(!strcmp(text,"range"))*value=LV_BAR_MODE_RANGE;
	else{ errno=EINVAL;return -1; }
	return 0;
}

static int xml_parse_slider_mode(const char*text,lv_slider_mode_t*value){
	if(!strcmp(text,"normal"))*value=LV_SLIDER_MODE_NORMAL;
	else if(!strcmp(text,"symmetrical"))*value=LV_SLIDER_MODE_SYMMETRICAL;
	else if(!strcmp(text,"range"))*value=LV_SLIDER_MODE_RANGE;
	else{ errno=EINVAL;return -1; }
	return 0;
}

static int xml_parse_bar_orientation(const char*text,lv_bar_orientation_t*value){
	if(!strcmp(text,"auto"))*value=LV_BAR_ORIENTATION_AUTO;
	else if(!strcmp(text,"horizontal"))*value=LV_BAR_ORIENTATION_HORIZONTAL;
	else if(!strcmp(text,"vertical"))*value=LV_BAR_ORIENTATION_VERTICAL;
	else{ errno=EINVAL;return -1; }
	return 0;
}

static int xml_parse_arc_mode(const char*text,lv_arc_mode_t*value){
	if(!strcmp(text,"normal"))*value=LV_ARC_MODE_NORMAL;
	else if(!strcmp(text,"symmetrical"))*value=LV_ARC_MODE_SYMMETRICAL;
	else if(!strcmp(text,"reverse"))*value=LV_ARC_MODE_REVERSE;
	else{ errno=EINVAL;return -1; }
	return 0;
}

static int xml_apply_named_styles(
	xml_parser_state*state,lv_obj_t*obj,const char*text
){
	aux_lv_xml_doc*doc=state->doc;
	char buffer[XML_TEXT_MAX],*save=NULL;
	const char*resolved=xml_value(doc,text);
	if(!resolved)
		return xml_fail(doc,state->path,0,errno?errno:ENOENT,
			"unresolved style list \"%s\"",text);
	if(strlen(resolved)>=sizeof(buffer))
		return xml_fail(doc,state->path,0,E2BIG,"XML style list is too long");
	memcpy(buffer,resolved,strlen(resolved)+1);
	for(char*token=strtok_r(buffer," \t\r\n",&save);token;
		token=strtok_r(NULL," \t\r\n",&save)){
		char*selector_text=strchr(token,':');
		lv_style_selector_t selector=0;
		xml_style*style;
		if(selector_text)*selector_text++=0;
		if(selector_text&&xml_style_selector(selector_text,&selector)<0)
			return xml_fail(doc,state->path,0,errno?errno:EINVAL,
				"invalid style selector in \"%s\"",token);
		if(token[0]=='$')
			return xml_fail(doc,state->path,0,ENOTSUP,
				"component style parameters are unsupported");
		if(!(style=xml_style_find(doc,token)))
			return xml_fail(doc,state->path,0,ENOENT,
				"unknown XML style \"%s\"",token);
		lv_obj_add_style(obj,&style->style,selector);
	}
	return 0;
}

static int xml_apply_flag(
	xml_parser_state*state,lv_obj_t*obj,const char*text,lv_obj_flag_t flag
){
	bool enabled;
	const char*value=xml_value(state->doc,text);
	if(!value)
		return xml_fail(state->doc,state->path,0,errno?errno:ENOENT,
			"unresolved flag value \"%s\"",text);
	if(xml_parse_bool(value,&enabled)<0)
		return xml_fail(state->doc,state->path,0,errno,
			"invalid flag value \"%s\"",value);
	if(enabled)lv_obj_add_flag(obj,flag);
	else lv_obj_remove_flag(obj,flag);
	return 0;
}

static int xml_apply_state(
	xml_parser_state*parser,lv_obj_t*obj,const char*text,lv_state_t state_value
){
	bool enabled;
	const char*value=xml_value(parser->doc,text);
	if(!value)
		return xml_fail(parser->doc,parser->path,0,errno?errno:ENOENT,
			"unresolved state value \"%s\"",text);
	if(xml_parse_bool(value,&enabled)<0)
		return xml_fail(parser->doc,parser->path,0,errno,
			"invalid state value \"%s\"",value);
	obj=aux_lv_xml_control(parser->doc,obj);
	if(enabled)lv_obj_add_state(obj,state_value);
	else lv_obj_remove_state(obj,state_value);
	return 0;
}

static int xml_bind_checked(
	xml_parser_state*state,lv_obj_t*obj,const char*name
){
	xml_subject*subject=xml_subject_find(state->doc,name);
	xml_binding*binding;
	if(!subject)
		return xml_fail(state->doc,state->path,0,ENOENT,
			"unknown subject \"%s\"",name);
	if(subject->display_attached)
		return xml_fail(state->doc,state->path,0,ENOTSUP,
			"a display subject cannot bind to a writable control");
	if(!lv_obj_bind_checked(obj,&subject->subject))
		return xml_fail(state->doc,state->path,0,EINVAL,
			"bind_checked needs an integer subject");
	if(!(binding=xml_add_binding(state->doc,NULL)))
		return xml_fail(state->doc,state->path,0,errno?errno:ENOMEM,
			"cannot record the checked binding");
	binding->subject=subject;binding->target=xml_object_find_obj(state->doc,obj);
	binding->write=true;
	subject->write_bindings++;
	return 0;
}

static int xml_bind_value(
	xml_parser_state*state,lv_obj_t*obj,const char*name,bool slider
){
	xml_subject*subject=xml_subject_find(state->doc,name);
	lv_observer_t*observer;
	xml_binding*binding;
	if(!subject)
		return xml_fail(state->doc,state->path,0,ENOENT,
			"unknown subject \"%s\"",name);
	if(subject->display_attached)
		return xml_fail(state->doc,state->path,0,ENOTSUP,
			"a display subject cannot bind to a writable control");
	observer=slider?lv_slider_bind_value(obj,&subject->subject):
		lv_arc_bind_value(obj,&subject->subject);
	if(!observer)
		return xml_fail(state->doc,state->path,0,EINVAL,
			"bind_value needs an integer subject");
	if(!(binding=xml_add_binding(state->doc,NULL)))
		return xml_fail(state->doc,state->path,0,errno?errno:ENOMEM,
			"cannot record the value binding");
	binding->subject=subject;binding->target=xml_object_find_obj(state->doc,obj);
	binding->write=true;
	subject->write_bindings++;
	return 0;
}

static bool xml_text_format_valid(const xml_subject *subject, const char *format)
{
	unsigned int conversions = 0;

	if (!format)
		return subject->type == XML_SUBJECT_STRING;
	/* LVGL supplies one argument, so reject extra or mismatched conversions. */
	for (; *format; format++) {
		unsigned int number = 0;

		if (*format != '%')
			continue;
		format++;
		if (*format == '%')
			continue;
		if (conversions++)
			return false;
		while (*format && strchr("-+ 0", *format)) {
			if (subject->type == XML_SUBJECT_STRING && *format != '-')
				return false;
			format++;
		}
		while (*format >= '0' && *format <= '9') {
			number = number * 10 + *format++ - '0';
			if (number > XML_STRING_MAX)
				return false;
		}
		if (*format == '.') {
			format++;
			number = 0;
			while (*format >= '0' && *format <= '9') {
				number = number * 10 + *format++ - '0';
				if (number > XML_STRING_MAX)
					return false;
			}
		}
		if (subject->type == XML_SUBJECT_INT) {
			if (*format != 'd' && *format != 'i')
				return false;
		} else if (*format != 's') {
			return false;
		}
	}
	return true;
}

static int xml_bind_text(
	xml_parser_state*state,lv_obj_t*obj,const char*value
){
	char buffer[XML_TEXT_MAX],*space,*format=NULL;
	xml_subject*subject;
	xml_binding*binding;
	size_t length;
	if(strlen(value)>=sizeof(buffer))
		return xml_fail(state->doc,state->path,0,E2BIG,
			"bind_text value is too long");
	memcpy(buffer,value,strlen(value)+1);
	space=strpbrk(buffer," \t\r\n");
	if(space){
		*space++=0;
		while(*space&&isspace((unsigned char)*space))space++;
		format=space;
	}
	if(!(subject=xml_subject_find(state->doc,buffer)))
		return xml_fail(state->doc,state->path,0,ENOENT,
			"unknown bind_text subject \"%s\"",buffer);
	if(format&&format[0]=='\''){
		format++;
		length=strlen(format);
		if(length&&format[length-1]=='\'')format[length-1]=0;
	}
	if(format&&!format[0])format=NULL;
	if (!xml_text_format_valid(subject, format))
		return xml_fail(state->doc, state->path, 0, EINVAL,
			"invalid text binding format");
	if(!(binding=xml_add_binding(state->doc,format)))
		return xml_fail(state->doc,state->path,0,errno?errno:ENOMEM,
			"cannot record the text binding");
	/* LVGL keeps the format pointer for later subject updates. */
	if(!lv_label_bind_text(obj,&subject->subject,binding->format))
		return xml_fail(state->doc,state->path,0,EINVAL,
			"bind_text needs a string or integer subject");
	binding->subject=subject;
	binding->target=xml_object_find_obj(state->doc,obj);
	subject->text_bindings++;
	return 0;
}

static int xml_apply_widget_attr(
	xml_parser_state*state,lv_obj_t*obj,enum xml_widget_kind kind,
	const char*name,const char*text
){
	aux_lv_xml_doc*doc=state->doc;
	const char*value=xml_attr_value(doc,name,text);
	int32_t first,second;
	lv_anim_enable_t anim;
	if(!value)
		return xml_fail(doc,state->path,0,errno?errno:ENOENT,
			"unresolved value for \"%s\"",name);
	if(kind==XML_WIDGET_LABEL){
		if(!strcmp(name,"text")){ lv_label_set_text(obj,value);return 0; }
		if(!strcmp(name,"long_mode")){
			lv_label_long_mode_t mode;
			if(xml_parse_long_mode(value,&mode)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid label long_mode \"%s\"",value);
			lv_label_set_long_mode(obj,mode);return 0;
		}
		if(!strcmp(name,"bind_text"))return xml_bind_text(state,obj,value);
	}
	if(kind==XML_WIDGET_CHECKBOX&&!strcmp(name,"text")){
		lv_checkbox_set_text(obj,value);return 0;
	}
	if(kind==XML_WIDGET_SLIDER){
		if(!strcmp(name,"value")){
			if(xml_parse_value_anim(value,&first,&anim)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid slider value \"%s\"",value);
			lv_slider_set_value(obj,first,anim);return 0;
		}
		if(!strcmp(name,"start_value")){
			if(xml_parse_value_anim(value,&first,&anim)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid slider start_value \"%s\"",value);
			lv_bar_set_start_value(obj,first,anim);return 0;
		}
		if(!strcmp(name,"mode")){
			lv_slider_mode_t mode;
			if(xml_parse_slider_mode(value,&mode)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid slider mode \"%s\"",value);
			lv_slider_set_mode(obj,mode);return 0;
		}
		if(!strcmp(name,"range_min")||!strcmp(name,"range_max")){
			int32_t minimum=lv_slider_get_min_value(obj);
			int32_t maximum=lv_slider_get_max_value(obj);
			if(xml_parse_int(value,&first)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid slider range value \"%s\"",value);
			if(!strcmp(name,"range_min"))minimum=first;else maximum=first;
			lv_slider_set_range(obj,minimum,maximum);return 0;
		}
		if(!strcmp(name,"range")){
			if(xml_parse_pair(value,&first,&second)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid slider range \"%s\"",value);
			lv_slider_set_range(obj,first,second);return 0;
		}
		if(!strcmp(name,"bind_value"))return xml_bind_value(state,obj,value,true);
		if(!strcmp(name,"orientation"))
			return xml_fail(doc,state->path,0,ENOTSUP,
				"slider orientation is unsupported by this LVGL version");
	}
	if(kind==XML_WIDGET_BAR){
		if(!strcmp(name,"value")){
			if(xml_parse_value_anim(value,&first,&anim)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid bar value \"%s\"",value);
			lv_bar_set_value(obj,first,anim);return 0;
		}
		if(!strcmp(name,"start_value")){
			if(xml_parse_value_anim(value,&first,&anim)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid bar start_value \"%s\"",value);
			lv_bar_set_start_value(obj,first,anim);return 0;
		}
		if(!strcmp(name,"orientation")){
			lv_bar_orientation_t orientation;
			if(xml_parse_bar_orientation(value,&orientation)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid bar orientation \"%s\"",value);
			lv_bar_set_orientation(obj,orientation);return 0;
		}
		if(!strcmp(name,"mode")){
			lv_bar_mode_t mode;
			if(xml_parse_bar_mode(value,&mode)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid bar mode \"%s\"",value);
			lv_bar_set_mode(obj,mode);return 0;
		}
		if(!strcmp(name,"range")){
			if(xml_parse_pair(value,&first,&second)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid bar range \"%s\"",value);
			lv_bar_set_range(obj,first,second);return 0;
		}
		if(!strcmp(name,"bind_value"))
			return xml_fail(doc,state->path,0,ENOTSUP,
				"bar bind_value is unsupported");
	}
	if(kind==XML_WIDGET_ARC){
		if(!strcmp(name,"angles")||!strcmp(name,"bg_angles")){
			if(xml_parse_pair(value,&first,&second)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid arc angles \"%s\"",value);
			if(!strcmp(name,"angles"))lv_arc_set_angles(obj,first,second);
			else lv_arc_set_bg_angles(obj,first,second);
			return 0;
		}
		if(!strcmp(name,"range")){
			if(xml_parse_pair(value,&first,&second)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid arc range \"%s\"",value);
			lv_arc_set_range(obj,first,second);return 0;
		}
		if(!strcmp(name,"value")){
			if(xml_parse_int(value,&first)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid arc value \"%s\"",value);
			lv_arc_set_value(obj,first);return 0;
		}
		if(!strcmp(name,"mode")){
			lv_arc_mode_t mode;
			if(xml_parse_arc_mode(value,&mode)<0)
				return xml_fail(doc,state->path,0,errno,
					"invalid arc mode \"%s\"",value);
			lv_arc_set_mode(obj,mode);return 0;
		}
		if(!strcmp(name,"bind_value"))return xml_bind_value(state,obj,value,false);
	}
	if (kind == XML_WIDGET_TEXTAREA) {
		bool flag = false;

		if (!strcmp(name, "text")) {
			lv_textarea_set_text(obj, value);
			return 0;
		}
		if (!strcmp(name, "placeholder")) {
			lv_textarea_set_placeholder_text(obj, value);
			return 0;
		}
		if (!strcmp(name, "one_line")) {
			if (xml_parse_bool(value, &flag) < 0)
				return xml_fail(doc, state->path, 0, errno,
						"invalid textarea one_line");
			lv_textarea_set_one_line(obj, flag);
			return 0;
		}
		if (!strcmp(name, "password_mode")) {
			if (xml_parse_bool(value, &flag) < 0)
				return xml_fail(doc, state->path, 0, errno,
						"invalid textarea password_mode");
			lv_textarea_set_password_mode(obj, flag);
			return 0;
		}
		if (!strcmp(name, "max_length")) {
			if (xml_parse_int(value, &first) < 0 || first < 0)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid textarea max_length");
			lv_textarea_set_max_length(obj, (uint32_t)first);
			return 0;
		}
	}
	if (kind == XML_WIDGET_DROPDOWN) {
		if (!strcmp(name, "options")) {
			lv_dropdown_set_options(obj, value);
			return 0;
		}
		if (!strcmp(name, "selected")) {
			if (xml_parse_int(value, &first) < 0 || first < 0)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid dropdown selected");
			lv_dropdown_set_selected(obj, (uint32_t)first);
			return 0;
		}
	}
	if (kind == XML_WIDGET_ROLLER) {
		if (!strcmp(name, "options")) {
			lv_roller_set_options(obj, value,
					      LV_ROLLER_MODE_NORMAL);
			return 0;
		}
		if (!strcmp(name, "selected")) {
			if (xml_parse_int(value, &first) < 0 || first < 0)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid roller selected");
			lv_roller_set_selected(obj, (uint32_t)first,
					       LV_ANIM_OFF);
			return 0;
		}
		if (!strcmp(name, "visible_row_count")) {
			if (xml_parse_int(value, &first) < 0 || first < 1)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid visible_row_count");
			lv_roller_set_visible_row_count(obj, (uint32_t)first);
			return 0;
		}
	}
	if (kind == XML_WIDGET_IMAGE && !strcmp(name, "src")) {
		lv_image_set_src(obj, value);
		return 0;
	}
	if (kind == XML_WIDGET_M3_LIST_ITEM && !strcmp(name, "chevron")) {
		bool flag = false;

		if (xml_parse_bool(value, &flag) < 0)
			return xml_fail(doc, state->path, 0, errno,
					"invalid m3_list_item chevron");
		if (flag)
			(void)aux_m3_list_item_chevron(obj);
		return 0;
	}
	if (kind == XML_WIDGET_M3_TEXT_FIELD) {
		lv_obj_t *input = aux_m3_text_field_input(obj);
		bool flag = false;

		if (!input)
			return 0;
		if (!strcmp(name, "text")) {
			lv_textarea_set_text(input, value);
			return 0;
		}
		if (!strcmp(name, "one_line")) {
			if (xml_parse_bool(value, &flag) < 0)
				return xml_fail(doc, state->path, 0, errno,
						"invalid text_field one_line");
			lv_textarea_set_one_line(input, flag);
			return 0;
		}
		if (!strcmp(name, "password_mode")) {
			if (xml_parse_bool(value, &flag) < 0)
				return xml_fail(doc, state->path, 0, errno,
						"invalid text_field password_mode");
			lv_textarea_set_password_mode(input, flag);
			return 0;
		}
	}
	if (kind == XML_WIDGET_M3_PROGRESS_LINEAR) {
		if (!strcmp(name, "max")) {
			if (xml_parse_int(value, &first) < 0 || first < 1)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid progress max");
			lv_bar_set_range(obj, 0, first);
			return 0;
		}
		if (!strcmp(name, "value")) {
			if (xml_parse_int(value, &first) < 0)
				return xml_fail(doc, state->path, 0, EINVAL,
						"invalid progress value");
			lv_bar_set_value(obj, first, LV_ANIM_OFF);
			return 0;
		}
	}
	if (kind == XML_WIDGET_M3_PROGRESS_CIRCULAR && !strcmp(name, "size")) {
		if (xml_parse_int(value, &first) < 0 || first < 8)
			return xml_fail(doc, state->path, 0, EINVAL,
					"invalid progress size");
		first = aux_m3_dp(first);
		lv_obj_set_size(obj, first, first);
		return 0;
	}
	return 0;
}

static int xml_apply_common_attr(
	xml_parser_state*state,lv_obj_t*obj,enum xml_widget_kind kind,
	const char*name,const char*text
){
	aux_lv_xml_doc*doc=state->doc;
	const char*value;
	int32_t number;
	if(!strcmp(name,"name")||!strcmp(name,"styles")||!strcmp(name,"class"))
		return 0;
	if(!strcmp(name,"x")||!strcmp(name,"y")||!strcmp(name,"width")||
	   !strcmp(name,"height")){
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved geometry value \"%s\"",text);
		if(xml_parse_size(value,&number)<0)
			return xml_fail(doc,state->path,0,errno,
				"invalid geometry value \"%s\"",value);
		if(!strcmp(name,"x"))lv_obj_set_x(obj,number);
		else if(!strcmp(name,"y"))lv_obj_set_y(obj,number);
		else if(!strcmp(name,"width"))lv_obj_set_width(obj,number);
		else lv_obj_set_height(obj,number);
		return 0;
	}
	if(!strcmp(name,"align")){
		lv_align_t align;
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved align value \"%s\"",text);
		if(xml_parse_align(value,&align)<0)
			return xml_fail(doc,state->path,0,errno,
				"invalid align value \"%s\"",value);
		lv_obj_set_align(obj,align);return 0;
	}
	if(!strcmp(name,"flex_flow")){
		lv_flex_flow_t flow;
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved flex_flow value \"%s\"",text);
		if(xml_parse_flex_flow(value,&flow)<0)
			return xml_fail(doc,state->path,0,errno,
				"invalid flex_flow value \"%s\"",value);
		lv_obj_set_flex_flow(obj,flow);return 0;
	}
	if(!strcmp(name,"flex_grow")){
		int error;
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved flex_grow value \"%s\"",text);
		if(xml_parse_int(value,&number)<0){
			error=errno;
			return xml_fail(doc,state->path,0,error,
				"invalid flex_grow value \"%s\"",value);
		}
		if(number<0||number>UINT8_MAX)
			return xml_fail(doc,state->path,0,
				EINVAL,
				"invalid flex_grow value \"%s\"",value);
		lv_obj_set_flex_grow(obj,(uint8_t)number);return 0;
	}
	if(!strcmp(name,"ext_click_area")){
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved ext_click_area \"%s\"",text);
		if(xml_parse_int(value,&number)<0)
			return xml_fail(doc,state->path,0,errno,
				"invalid ext_click_area \"%s\"",value);
		lv_obj_set_ext_click_area(obj,number);return 0;
	}
	if(!strcmp(name,"bind_checked")){
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved bind_checked subject \"%s\"",text);
		return xml_bind_checked(state,obj,value);
	}
	if(!strncmp(name,"style_",6)){
		if(xml_style_attr(doc,obj,name,text)<0)
			return xml_fail(doc,state->path,0,errno?errno:ENOTSUP,
				"invalid or unsupported style attribute \"%s\"",name);
		return 0;
	}
#define XML_FLAG(attr,flag) if(!strcmp(name,attr))\
	return xml_apply_flag(state,obj,text,flag)
	XML_FLAG("hidden",LV_OBJ_FLAG_HIDDEN);
	XML_FLAG("clickable",LV_OBJ_FLAG_CLICKABLE);
	XML_FLAG("click_focusable",LV_OBJ_FLAG_CLICK_FOCUSABLE);
	XML_FLAG("checkable",LV_OBJ_FLAG_CHECKABLE);
	XML_FLAG("scrollable",LV_OBJ_FLAG_SCROLLABLE);
	XML_FLAG("scroll_elastic",LV_OBJ_FLAG_SCROLL_ELASTIC);
	XML_FLAG("scroll_momentum",LV_OBJ_FLAG_SCROLL_MOMENTUM);
	XML_FLAG("scroll_one",LV_OBJ_FLAG_SCROLL_ONE);
	XML_FLAG("scroll_chain_hor",LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
	XML_FLAG("scroll_chain_ver",LV_OBJ_FLAG_SCROLL_CHAIN_VER);
	XML_FLAG("scroll_chain",LV_OBJ_FLAG_SCROLL_CHAIN);
	XML_FLAG("scroll_on_focus",LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	XML_FLAG("scroll_with_arrow",LV_OBJ_FLAG_SCROLL_WITH_ARROW);
	XML_FLAG("snappable",LV_OBJ_FLAG_SNAPPABLE);
	XML_FLAG("press_lock",LV_OBJ_FLAG_PRESS_LOCK);
	XML_FLAG("event_bubble",LV_OBJ_FLAG_EVENT_BUBBLE);
	XML_FLAG("gesture_bubble",LV_OBJ_FLAG_GESTURE_BUBBLE);
	XML_FLAG("adv_hittest",LV_OBJ_FLAG_ADV_HITTEST);
	XML_FLAG("ignore_layout",LV_OBJ_FLAG_IGNORE_LAYOUT);
	XML_FLAG("floating",LV_OBJ_FLAG_FLOATING);
	XML_FLAG("send_draw_task_events",LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
	XML_FLAG("overflow_visible",LV_OBJ_FLAG_OVERFLOW_VISIBLE);
	XML_FLAG("flex_in_new_track",LV_OBJ_FLAG_FLEX_IN_NEW_TRACK);
#undef XML_FLAG
#define XML_STATE(attr,state_value) if(!strcmp(name,attr))\
	return xml_apply_state(state,obj,text,state_value)
	XML_STATE("checked",LV_STATE_CHECKED);
	XML_STATE("focused",LV_STATE_FOCUSED);
	XML_STATE("focus_key",LV_STATE_FOCUS_KEY);
	XML_STATE("edited",LV_STATE_EDITED);
	XML_STATE("hovered",LV_STATE_HOVERED);
	XML_STATE("pressed",LV_STATE_PRESSED);
	XML_STATE("scrolled",LV_STATE_SCROLLED);
	XML_STATE("disabled",LV_STATE_DISABLED);
#undef XML_STATE
	return xml_apply_widget_attr(state,obj,kind,name,text);
}

static int xml_apply_attrs(
	xml_parser_state*state,mxml_node_t*node,lv_obj_t*obj,enum xml_widget_kind kind
){
	int count=xml_attr_count(node);
	const char*styles=mxmlElementGetAttr(node,"styles");
	const char*classes=mxmlElementGetAttr(node,"class");
	if(styles&&xml_apply_named_styles(state,obj,styles)<0)return -1;
	if(classes){
		const char*value=xml_value(state->doc,classes);
		if(!value)
			return xml_fail(state->doc,state->path,0,errno?errno:ENOENT,
				"unresolved class value \"%s\"",classes);
		if(aux_css_set_class(obj,value)<0)
			return xml_fail(state->doc,state->path,0,errno,
				"invalid CSS class list \"%s\"",value);
	}
	for(int index=0;index<count;index++){
		const char*name=NULL;
		const char*value=mxmlElementGetAttrByIndex(node,index,&name);
		if(!name||!value||!strcmp(name,"extends"))continue;
		if(xml_apply_common_attr(state,obj,kind,name,value)<0)return -1;
	}
	return 0;
}

static int xml_parse_const(
	xml_parser_state*state,mxml_node_t*node,const char*tag
){
	aux_lv_xml_doc*doc=state->doc;
	const char*name=mxmlElementGetAttr(node,"name");
	const char*value=mxmlElementGetAttr(node,"value");
	xml_const*item;
	char*name_copy=NULL,*value_copy=NULL;
	if(!name||!value)
		return xml_fail(doc,state->path,0,EINVAL,
			"constant is missing name or value");
	if(!xml_attrs_are(node,"name","value"))
		return xml_fail(doc,state->path,0,EINVAL,
			"constant has unsupported attributes");
	if(strcmp(tag,"px")&&strcmp(tag,"int")&&strcmp(tag,"color")&&
	   strcmp(tag,"string"))
		return xml_fail(doc,state->path,0,ENOTSUP,
			"unsupported constant type \"%s\"",tag);
	if(xml_const_count(doc)>=XML_CONST_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many XML constants");
	if(xml_const_exists(doc,name))
		return xml_fail(doc,state->path,0,EINVAL,
			"duplicate constant \"%s\"",name);
	if(xml_name_dup(name,&name_copy)<0)
		return xml_fail(doc,state->path,0,errno,
			"invalid constant name \"%s\"",name);
	if(xml_text_dup(value,&value_copy,XML_STRING_MAX)<0){
		int error=errno;free(name_copy);
		return xml_fail(doc,state->path,0,error,
			"constant value for \"%s\" is invalid",name);
	}
	if(!(item=calloc(1,sizeof(*item)))){
		free(name_copy);free(value_copy);
		return xml_fail(doc,state->path,0,ENOMEM,
			"cannot allocate a constant");
	}
	*item=(xml_const){.name=name_copy,.value=value_copy,.next=doc->consts};
	doc->consts=item;
	return 0;
}

static int xml_parse_consts(xml_parser_state*state,mxml_node_t*node){
	if(xml_attr_count(node))
		return xml_fail(state->doc,state->path,0,EINVAL,
			"consts has unsupported attributes");
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child)){
		mxml_type_t type=mxmlGetType(child);
		if(type==MXML_ELEMENT){
			if(xml_element_ignored(mxmlGetElement(child)))continue;
			if(xml_parse_const(state,child,mxmlGetElement(child))<0)return -1;
		}else if(!xml_text_is_space(mxmlGetOpaque(child))){
			return xml_fail(state->doc,state->path,0,EINVAL,
				"unexpected text in consts");
		}
	}
	return 0;
}

static int xml_parse_style(xml_parser_state*state,mxml_node_t*node){
	aux_lv_xml_doc*doc=state->doc;
	const char*name=mxmlElementGetAttr(node,"name");
	xml_style*item;
	char*copy=NULL;
	int count=xml_attr_count(node);
	if(!name)
		return xml_fail(doc,state->path,0,EINVAL,"style is missing its name");
	if((unsigned)count>XML_ATTRIBUTE_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many style attributes");
	for(int index=0;index<count;index++){
		const char*key=NULL;
		(void)mxmlElementGetAttrByIndex(node,index,&key);
		if(!key||!key[0])
			return xml_fail(doc,state->path,0,EINVAL,
				"style has an empty attribute name");
	}
	if(xml_style_find(doc,name))
		return xml_fail(doc,state->path,0,EINVAL,
			"duplicate style \"%s\"",name);
	if(xml_style_count(doc)>=XML_STYLE_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many XML styles");
	if(xml_name_dup(name,&copy)<0)
		return xml_fail(doc,state->path,0,errno,
			"invalid style name \"%s\"",name);
	if(!(item=calloc(1,sizeof(*item)))){
		free(copy);
		return xml_fail(doc,state->path,0,ENOMEM,
			"cannot allocate a style");
	}
	item->name=copy;
	lv_style_init(&item->style);
	item->initialized=true;
	item->next=doc->styles;
	doc->styles=item;
	for(int index=0;index<count;index++){
		const char*key=NULL;
		const char*text=mxmlElementGetAttrByIndex(node,index,&key);
		const char*value;
		if(!key||!strcmp(key,"name"))continue;
		if(!(value=xml_value(doc,text)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved style value for \"%s\"",key);
		if(xml_style_set(&item->style,key,value)<0)
			return xml_fail(doc,state->path,0,errno?errno:ENOTSUP,
				"unsupported style property \"%s\"",key);
	}
	return 0;
}

static int xml_parse_styles(xml_parser_state*state,mxml_node_t*node){
	if(xml_attr_count(node))
		return xml_fail(state->doc,state->path,0,EINVAL,
			"styles has unsupported attributes");
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child)){
		mxml_type_t type=mxmlGetType(child);
		if(type==MXML_ELEMENT){
			if(xml_element_ignored(mxmlGetElement(child)))continue;
			if(strcmp(mxmlGetElement(child),"style"))
				return xml_fail(state->doc,state->path,0,ENOTSUP,
					"unsupported style entry \"%s\"",mxmlGetElement(child));
			if(xml_parse_style(state,child)<0)return -1;
		}else if(!xml_text_is_space(mxmlGetOpaque(child))){
			return xml_fail(state->doc,state->path,0,EINVAL,
				"unexpected text in styles");
		}
	}
	return 0;
}

static int xml_parse_subject(xml_parser_state*state,mxml_node_t*node,const char*tag){
	aux_lv_xml_doc*doc=state->doc;
	const char*name=mxmlElementGetAttr(node,"name");
	const char*value=mxmlElementGetAttr(node,"value");
	xml_subject*item;
	char*name_copy=NULL;
	int32_t number;
	size_t size;
	if(!name||!value)
		return xml_fail(doc,state->path,0,EINVAL,
			"subject is missing name or value");
	if(!xml_attrs_are(node,"name","value"))
		return xml_fail(doc,state->path,0,EINVAL,
			"subject has unsupported attributes");
	if(strcmp(tag,"int")&&strcmp(tag,"string"))
		return xml_fail(doc,state->path,0,ENOTSUP,
			"unsupported subject type \"%s\"",tag);
	if(xml_subject_count(doc)>=XML_SUBJECT_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many XML subjects");
	if(xml_subject_find(doc,name))
		return xml_fail(doc,state->path,0,EINVAL,
			"duplicate subject \"%s\"",name);
	if(xml_name_dup(name,&name_copy)<0)
		return xml_fail(doc,state->path,0,errno,
			"invalid subject name \"%s\"",name);
	if(!(item=calloc(1,sizeof(*item)))){
		free(name_copy);
		return xml_fail(doc,state->path,0,ENOMEM,
			"cannot allocate a subject");
	}
	item->name=name_copy;
	if(!strcmp(tag,"int")){
		if(xml_parse_int(value,&number)<0){
			int error=errno;
			free(item->name);free(item);
			return xml_fail(doc,state->path,0,error,
				"invalid integer subject \"%s\"",name);
		}
		lv_subject_init_int(&item->subject,number);
		item->fallback_int=number;
		item->type=XML_SUBJECT_INT;
	}else{
		size=XML_STRING_MAX;
		if(strlen(value)>=size||memchr(value,0,strlen(value))||
			!xml_utf8_valid(value,strlen(value))){
			free(item->name);free(item);
			return xml_fail(doc,state->path,0,
				strlen(value)>=size?E2BIG:EILSEQ,
				"invalid string subject \"%s\"",name);
		}
		if(!(item->buffer=malloc(size))||!(item->previous=malloc(size))||
		   !(item->fallback=malloc(size))){
			free(item->buffer);free(item->previous);
			free(item->fallback);
			free(item->name);free(item);
			return xml_fail(doc,state->path,0,ENOMEM,
				"cannot allocate string subject \"%s\"",name);
		}
		item->size=size;
		snprintf(item->fallback,size,"%s",value);
		lv_subject_init_string(&item->subject,item->buffer,item->previous,
			size,value);
		item->type=XML_SUBJECT_STRING;
	}
	item->initialized=true;
	item->next=doc->subjects;
	doc->subjects=item;
	return 0;
}

static int xml_parse_subjects(xml_parser_state*state,mxml_node_t*node){
	if(xml_attr_count(node))
		return xml_fail(state->doc,state->path,0,EINVAL,
			"subjects has unsupported attributes");
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child)){
		mxml_type_t type=mxmlGetType(child);
		if(type==MXML_ELEMENT){
			const char*tag=mxmlGetElement(child);
			if(xml_element_ignored(tag))continue;
			if(strcmp(tag,"int")&&strcmp(tag,"string"))
				return xml_fail(state->doc,state->path,0,ENOTSUP,
					"unsupported subject type \"%s\"",tag);
			if(xml_parse_subject(state,child,tag)<0)return -1;
		}else if(!xml_text_is_space(mxmlGetOpaque(child))){
			return xml_fail(state->doc,state->path,0,EINVAL,
				"unexpected text in subjects");
		}
	}
	return 0;
}

static int xml_parse_event(
	xml_parser_state*state,mxml_node_t*node,xml_object*target
){
	aux_lv_xml_doc*doc=state->doc;
	const char*trigger=mxmlElementGetAttr(node,"trigger");
	const char*callback=mxmlElementGetAttr(node,"callback");
	const char*user_data=mxmlElementGetAttr(node,"user_data");
	const char*value=NULL,*resolved_trigger="clicked";
	lv_event_code_t code;
	xml_event*item;
	char*callback_copy=NULL,*trigger_copy=NULL,*user_data_copy=NULL;
	int count=xml_attr_count(node);
	if(count<2||count>3)
		return xml_fail(doc,state->path,0,EINVAL,
			"event has unsupported attributes");
	for(int index=0;index<count;index++){
		const char*name=NULL;
		(void)mxmlElementGetAttrByIndex(node,index,&name);
		if(!name||(strcmp(name,"trigger")&&strcmp(name,"callback")&&
		   strcmp(name,"user_data")))
			return xml_fail(doc,state->path,0,EINVAL,
				"event has unsupported attributes");
	}
	if(!callback||!callback[0])
		return xml_fail(doc,state->path,0,EINVAL,
			"event is missing its callback");
	if(!xml_event_room(doc,target))
		return xml_fail(doc,state->path,0,E2BIG,"too many XML events");
	if(trigger&&trigger[0]){
		if(!(value=xml_value(doc,trigger)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved event trigger \"%s\"",trigger);
		resolved_trigger=value;
	}
	code=xml_event_code(resolved_trigger);
	if(code==LV_EVENT_LAST)
		return xml_fail(doc,state->path,0,EINVAL,
			"invalid event trigger \"%s\"",resolved_trigger);
	if(user_data&&user_data[0]){
		if(!(value=xml_value(doc,user_data)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved event user_data \"%s\"",user_data);
		if(xml_text_dup(value,&user_data_copy,XML_TEXT_MAX)<0)
			return xml_fail(doc,state->path,0,errno,
				"event user_data is too long");
	}
	if(xml_text_dup(callback,&callback_copy,XML_STRING_MAX)<0||
	   xml_text_dup(resolved_trigger,&trigger_copy,XML_STRING_MAX)<0){
		int error=errno;
		free(user_data_copy);free(callback_copy);free(trigger_copy);
		return xml_fail(doc,state->path,0,error,
			"event callback or trigger is too long");
	}
	if(!(item=calloc(1,sizeof(*item)))){
		free(user_data_copy);free(callback_copy);free(trigger_copy);
		return xml_fail(doc,state->path,0,ENOMEM,
			"cannot allocate an event");
	}
	*item=(xml_event){.target=target,.callback=callback_copy,
		.trigger=trigger_copy,.user_data=user_data_copy,.code=code};
	if(!lv_obj_add_event_cb(aux_lv_xml_control(doc,target->obj),xml_event_dispatch,code,item)){
		free(item->callback);free(item->trigger);free(item->user_data);free(item);
		return xml_fail(doc,state->path,0,ENOMEM,
			"cannot attach an XML event");
	}
	item->next=doc->events;
	doc->events=item;
	return 0;
}

static int xml_parse_widget_node(
	xml_parser_state*state,mxml_node_t*node,lv_obj_t*parent,unsigned depth,
	bool is_view
);

static void xml_instances_reap(aux_lv_xml_doc*doc);

/* Makes nothing in the view, but one trial instance reports mistakes at load. */
static int xml_parse_template(xml_parser_state*state,mxml_node_t*node){
	aux_lv_xml_doc*doc=state->doc;
	xml_parser_state trial={.doc=doc,.path=state->path,.instance=true};
	mxml_node_t*root=NULL;
	xml_template*item;
	const char*name=mxmlElementGetAttr(node,"name");
	unsigned count=0;
	if(state->instance)
		return xml_fail(doc,state->path,0,EINVAL,"nested templates are unsupported");
	if(!name||xml_attr_count(node)!=1)
		return xml_fail(doc,state->path,0,EINVAL,"template takes a name and nothing else");
	for(xml_template*other=doc->templates;other;other=other->next){
		if(!strcmp(other->name,name))
			return xml_fail(doc,state->path,0,EINVAL,"duplicate template name \"%s\"",name);
		count++;
	}
	if(count>=XML_TEMPLATE_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"too many templates");
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;child=mxmlGetNextSibling(child)){
		if(mxmlGetType(child)!=MXML_ELEMENT){
			if(!xml_text_is_space(mxmlGetOpaque(child)))
				return xml_fail(doc,state->path,0,EINVAL,"unexpected text in template");
			continue;
		}
		if(xml_element_ignored(mxmlGetElement(child)))continue;
		if(root)return xml_fail(doc,state->path,0,EINVAL,"template has more than one widget");
		root=child;
	}
	if(!root)return xml_fail(doc,state->path,0,EINVAL,"template has no widget");
	if(!(item=calloc(1,sizeof(*item))))
		return xml_fail(doc,state->path,0,ENOMEM,"cannot allocate a template");
	if(xml_name_dup(name,&item->name)<0){
		int error=errno;
		free(item);
		return xml_fail(doc,state->path,0,error,"invalid template name \"%s\"",name);
	}
	item->node=root;item->next=doc->templates;
	doc->templates=item;
	if(xml_parse_widget_node(&trial,root,doc->root,1,false)<0)return -1;
	lv_obj_delete(trial.scope->obj);
	xml_instances_reap(doc);
	return 0;
}

static int xml_parse_widget_node(
	xml_parser_state*state,mxml_node_t*node,lv_obj_t*parent,unsigned depth,
	bool is_view
){
	aux_lv_xml_doc*doc=state->doc;
	const char*tag=mxmlGetElement(node);
	const char*name=mxmlElementGetAttr(node,"name");
	enum xml_widget_kind kind;
	xml_object*record;
	lv_obj_t*object;
	if(depth>AUX_LV_XML_DEPTH_MAX)
		return xml_fail(doc,state->path,0,E2BIG,"XML view is too deep");
	if(is_view){
		const char*extends=mxmlElementGetAttr(node,"extends");
		if(!extends)extends="lv_obj";
		else if(!(extends=xml_value(doc,extends)))
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved view type");
		if(xml_parse_kind(extends,&kind)<0)
			return xml_fail(doc,state->path,0,ENOTSUP,
				"unsupported view type \"%s\"",extends);
	}else{
		if(!strcmp(tag,"view"))
			return xml_fail(doc,state->path,0,ENOTSUP,
				"nested views are unsupported");
		if(xml_parse_kind(tag,&kind)<0)
			return xml_fail(doc,state->path,0,ENOTSUP,
				"unsupported XML widget \"%s\"",tag);
	}
	if(name&&name[0]=='#'){
		name=xml_value(doc,name);
		if(!name)
			return xml_fail(doc,state->path,0,errno?errno:ENOENT,
				"unresolved object name");
	}
	if(name&&name[0]=='$')
		return xml_fail(doc,state->path,0,ENOTSUP,
			"component parameter object names are unsupported");
	if(xml_validate_attrs(state,node,kind,is_view)<0)return -1;
	if (xml_create_object(state, parent, is_view, name,
			      kind, is_view ? NULL : tag, node, &record) < 0)
		return -1;
	object=record->obj;
	if(xml_apply_attrs(state,node,object,kind)<0)return -1;
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child)){
		mxml_type_t type=mxmlGetType(child);
		if(type==MXML_ELEMENT){
			const char*child_tag=mxmlGetElement(child);
			if(xml_element_ignored(child_tag))continue;
			if(!strncmp(child_tag,"lv_event-",9)){
				if(strcmp(child_tag,"lv_event-call_function"))
					return xml_fail(doc,state->path,0,ENOTSUP,
						"unsupported event element \"%s\"",child_tag);
				if(xml_parse_event(state,child,record)<0)return -1;
			}else if(!strcmp(child_tag,"template")){
				if(xml_parse_template(state,child)<0)return -1;
			}else if(xml_parse_widget_node(state,child,object,depth+1,false)<0)
				return -1;
			}else if(!xml_text_is_space(mxmlGetOpaque(child))){
				return xml_fail(doc,state->path,0,EINVAL,
					"unexpected text in widget \"%s\"",tag);
		}
	}
	return 0;
}

static int xml_parse_component(
	xml_parser_state*state,lv_obj_t*parent,mxml_node_t*node,bool bare_view
){
	aux_lv_xml_doc*doc=state->doc;
	bool view_seen=false,consts_seen=false,styles_seen=false,subjects_seen=false;
	unsigned metadata_rank=0;
	if(!bare_view&&xml_attr_count(node))
		return xml_fail(doc,state->path,0,EINVAL,
			"component has unsupported attributes");
	if(bare_view)return xml_parse_widget_node(state,node,parent,1,true);
	for(mxml_node_t*child=mxmlGetFirstChild(node);child;
		child=mxmlGetNextSibling(child)){
		mxml_type_t type=mxmlGetType(child);
		const char*tag;
		if(type!=MXML_ELEMENT){
			if(!xml_text_is_space(mxmlGetOpaque(child)))
				return xml_fail(doc,state->path,0,EINVAL,
					"unexpected text in component");
			continue;
		}
		tag=mxmlGetElement(child);
		if(xml_element_ignored(tag))continue;
		if(!strcmp(tag,"view")){
			if(view_seen)
				return xml_fail(doc,state->path,0,EINVAL,
					"component has more than one view");
			if(xml_parse_widget_node(state,child,parent,1,true)<0)return -1;
			view_seen=true;
			continue;
		}
		if(view_seen)
			return xml_fail(doc,state->path,0,EINVAL,
				"metadata must precede the view");
		if(!strcmp(tag,"consts")||!strcmp(tag,"styles")||
		   !strcmp(tag,"subjects")){
			unsigned rank=!strcmp(tag,"consts")?1:!strcmp(tag,"styles")?2:3;
			bool*seen=!strcmp(tag,"consts")?&consts_seen:
				!strcmp(tag,"styles")?&styles_seen:&subjects_seen;
			if(*seen)
				return xml_fail(doc,state->path,0,EINVAL,
					"duplicate metadata section \"%s\"",tag);
			if(rank<metadata_rank)
				return xml_fail(doc,state->path,0,EINVAL,
					"metadata sections are out of order");
			metadata_rank=rank;
			*seen=true;
			if(rank==1&&xml_parse_consts(state,child)<0)return -1;
			if(rank==2&&xml_parse_styles(state,child)<0)return -1;
			if(rank==3&&xml_parse_subjects(state,child)<0)return -1;
			continue;
		}
		if(!strcmp(tag,"api")||!strcmp(tag,"gradients")||
		   !strcmp(tag,"fonts")||!strcmp(tag,"images")||
		   !strcmp(tag,"widget"))
			return xml_fail(doc,state->path,0,ENOTSUP,
				"unsupported component metadata \"%s\"",tag);
		return xml_fail(doc,state->path,0,EINVAL,
			"unknown component element \"%s\"",tag);
	}
	if(!view_seen)
		return xml_fail(doc,state->path,0,EINVAL,
			"component has no view");
	return 0;
}

static void xml_document_scan(
	mxml_node_t*tree,int*elements,mxml_node_t**found
){
	for(mxml_node_t*node=tree;node;node=mxmlGetNextSibling(node)){
		const char*tag;
		if(mxmlGetType(node)!=MXML_ELEMENT)continue;
		tag=mxmlGetElement(node);
		if(xml_element_ignored(tag)){
			/* mxml nests the document below a leading <?xml ...?> node. */
			if(tag&&!strncmp(tag,"?xml",4))
				xml_document_scan(mxmlGetFirstChild(node),elements,found);
			continue;
		}
		*found=node;
		(*elements)++;
	}
}

static mxml_node_t*xml_document_element(mxml_node_t*tree,int*elements){
	mxml_node_t*found=NULL;
	*elements=0;
	xml_document_scan(tree,elements,&found);
	return found;
}

/* The actions of an app bar are off the view's tree while they are in its menu. */
static int xml_css_apply_moved(const aux_lv_xml_doc*doc,const aux_css_sheet*css){
	for(xml_object*item=doc->objects;item;item=item->next){
		const lv_obj_t*at=item->obj;
		while(at&&at!=doc->root)at=lv_obj_get_parent(at);
		if(item->obj&&!at&&aux_css_apply_object(css,item->obj)<0)return -1;
	}
	return 0;
}

aux_lv_xml_doc*aux_lv_xml_load(
	lv_obj_t*parent,const char*text,size_t length,const char*path,
	const struct aux_lv_xml_options*options,aux_lv_xml_diag*diag
){
	aux_lv_xml_doc*doc=NULL;
	mxml_node_t*tree=NULL,*element;
	xml_parser_state state;
	char*source=NULL;
	const char*tag;
	int elements=0,error=EINVAL;
	if(diag)*diag=(aux_lv_xml_diag){0};
	if(!parent||!text){ errno=EINVAL;goto fail; }
	if(!length||length>AUX_LV_XML_SOURCE_MAX){ errno=E2BIG;goto fail; }
	if(memchr(text,0,length)){ errno=EINVAL;goto fail; }
	if(!xml_utf8_valid(text,length)){ errno=EILSEQ;goto fail; }
	if((error=xml_preflight(text,length))){
		if(diag){
			diag->preflight_failed=true;
			diag->line=1;
		}
		errno=error;goto fail;
	}
	if(!(source=malloc(length+1))){ errno=ENOMEM;goto fail; }
	memcpy(source,text,length);source[length]=0;
	if(!(doc=calloc(1,sizeof(*doc)))){ errno=ENOMEM;goto fail; }
	doc->parent=parent;
	doc->diag=diag;
	if(options){
		doc->event=options->event;
		doc->event_opaque=options->event_opaque;
		doc->closing=options->closing;
		doc->closing_opaque=options->closing_opaque;
	}
	state=(xml_parser_state){.doc=doc,.path=path?path:"<xml>"};
	xml_mxml_error_seen=false;
	xml_mxml_error_text[0]=0;
	mxmlSetErrorCallback(xml_mxml_error);
	tree=mxmlLoadString(NULL,source,MXML_OPAQUE_CALLBACK);
	mxmlSetErrorCallback(NULL);
	free(source);source=NULL;
	if(!tree||xml_mxml_error_seen){
		error=EINVAL;
		if(doc->diag){
			doc->diag->error=error;
			doc->diag->line=xml_mxml_line(xml_mxml_error_text);
			doc->diag->column=0;
			snprintf(doc->diag->path,sizeof(doc->diag->path),"%s",state.path);
			snprintf(doc->diag->message,sizeof(doc->diag->message),"%s",
				xml_mxml_error_seen?xml_mxml_error_text:"empty XML document");
		}
		errno=error;
		goto fail;
	}
	element=xml_document_element(tree,&elements);
	if(!element||elements!=1){
		error=EINVAL;
		xml_fail(doc,state.path,0,error,
			elements!=1?"XML document must have one root element":
			"XML document has no element");
		goto fail;
	}
	tag=mxmlGetElement(element);
	if(!strcmp(tag,"component")){
		if(xml_parse_component(&state,parent,element,false)<0)goto fail;
	}else if(!strcmp(tag,"view")){
		if(xml_parse_component(&state,parent,element,true)<0)goto fail;
	}else{
		error=ENOTSUP;
		xml_fail(doc,state.path,0,error,
			"unsupported XML root element \"%s\"",tag);
		goto fail;
	}
	if(!doc->root||!doc->root_record||!doc->root_record->obj){
		error=EINVAL;
		xml_fail(doc,state.path,0,error,"XML document created no view");
		goto fail;
	}
	if(options&&options->css&&(aux_css_apply(options->css,doc->root)<0||
		xml_css_apply_moved(doc,options->css)<0)){
		error=errno?errno:ENOMEM;
		xml_fail(doc,state.path,0,error,"cannot apply CSS to the XML view");
		goto fail;
	}
	/* Diagnostics are only written while the document is being built. */
	doc->diag=NULL;
	if(doc->templates)doc->tree=tree;
	else xml_tree_delete(tree);
	return doc;
fail:
	error=errno?errno:error;
	free(source);
	xml_tree_delete(tree);
	if(doc){
		doc->is_closing=true;
		doc->event=NULL;
		xml_doc_finalize(doc);
	}
	if(diag&&!diag->error){
		diag->error=error;
		snprintf(diag->path,sizeof(diag->path),"%s",path?path:"<xml>");
		snprintf(diag->message,sizeof(diag->message),"%s",strerror(error));
	}
	errno=error;
	return NULL;
}

lv_obj_t*aux_lv_xml_find(const aux_lv_xml_doc*doc,const char*name){
	xml_object*item;
	if(!doc||!name){ errno=EINVAL;return NULL; }
	if(doc->is_closing){ errno=ENOENT;return NULL; }
	item=xml_object_find_name(doc,NULL,name);
	if(!item){ errno=ENOENT;return NULL; }
	return item->obj;
}

lv_obj_t*aux_lv_xml_find_in(
	const aux_lv_xml_doc*doc,const lv_obj_t*instance,const char*name
){
	const xml_object*scope,*item;
	if(!doc||!instance||!name){ errno=EINVAL;return NULL; }
	if(doc->is_closing||!(scope=xml_object_find_obj(doc,instance))||scope->scope!=scope||
		!(item=xml_object_find_name(doc,scope,name))){ errno=ENOENT;return NULL; }
	return item->obj;
}

static const xml_template*xml_template_find(const aux_lv_xml_doc*doc,const char*name){
	for(const xml_template*item=doc->templates;item;item=item->next)
		if(!strcmp(item->name,name))return item;
	return NULL;
}

bool aux_lv_xml_has_template(const aux_lv_xml_doc*doc,const char*name){
	return doc&&!doc->is_closing&&name&&xml_template_find(doc,name);
}

/* Drops the records of deleted instances, which a view may make any number of. */
static void xml_instances_reap(aux_lv_xml_doc*doc){
	if(doc->callback_depth)return;
	for(xml_event**link=&doc->events;*link;){
		xml_event*item=*link;
		if(!item->target->scope||item->target->obj){link=&item->next;continue;}
		*link=item->next;
		free(item->callback);free(item->trigger);free(item->user_data);free(item);
	}
	for(xml_binding**link=&doc->bindings;*link;){
		xml_binding*item=*link;
		if(item->target){link=&item->next;continue;}
		*link=item->next;
		free(item->format);free(item);
	}
	for(xml_object**link=&doc->objects;*link;){
		xml_object*item=*link;
		if(!item->scope||item->obj){link=&item->next;continue;}
		*link=item->next;
		free(item->name);free(item);
	}
}

lv_obj_t*aux_lv_xml_instantiate(
	aux_lv_xml_doc*doc,lv_obj_t*parent,const char*name,const aux_css_sheet*css
){
	const xml_template*item;
	xml_parser_state state={.doc=doc,.path="<template>",.instance=true};
	if(!doc||doc->is_closing||!parent||!name){ errno=EINVAL;return NULL; }
	if(!aux_lv_xml_contains(doc,parent)||!(item=xml_template_find(doc,name))){
		errno=ENOENT;return NULL;
	}
	xml_instances_reap(doc);
	if(xml_parse_widget_node(&state,item->node,parent,1,false)<0||
		(css&&aux_css_apply(css,state.scope->obj)<0)){
		int error=errno?errno:ENOMEM;
		if(state.scope&&state.scope->obj)lv_obj_delete(state.scope->obj);
		errno=error;
		return NULL;
	}
	return state.scope->obj;
}

bool aux_lv_xml_contains(const aux_lv_xml_doc*doc,const lv_obj_t*obj){
	if(!doc||!obj){ errno=EINVAL;return false; }
	if(doc->is_closing){ errno=ENOENT;return false; }
	for(xml_object*item=doc->objects;item;item=item->next)
		if(item->obj==obj)return true;
	errno=ENOENT;
	return false;
}

const char*aux_lv_xml_name_of(const aux_lv_xml_doc*doc,const lv_obj_t*obj){
	if(!doc||!obj){ errno=EINVAL;return NULL; }
	if(doc->is_closing){ errno=ENOENT;return NULL; }
	for(xml_object*item=doc->objects;item;item=item->next)
		if(item->obj==obj)return item->name;
	errno=ENOENT;
	return NULL;
}

lv_obj_t*aux_lv_xml_control(const aux_lv_xml_doc*doc,lv_obj_t*obj){
	const xml_object*item=doc&&obj?xml_object_find_obj(doc,obj):NULL;
	lv_obj_t*control=NULL;
	if(item&&item->kind==XML_WIDGET_M3_TEXT_FIELD)control=aux_m3_text_field_input(obj);
	else if(item&&item->kind==XML_WIDGET_M3_APP_BAR)control=aux_m3_app_bar_navigation(obj);
	return control?control:obj;
}

lv_obj_t*aux_lv_xml_label(const aux_lv_xml_doc*doc,lv_obj_t*obj){
	const xml_object*item=doc&&obj?xml_object_find_obj(doc,obj):NULL;
	if(!item)return NULL;
	if(item->kind==XML_WIDGET_M3_APP_BAR)return aux_m3_app_bar_title(obj);
	if(item->kind!=XML_WIDGET_M3_LIST_ITEM)return NULL;
	/* The icon is a label of its own; the headline is the first of the text column. */
	for(uint32_t index=0;index<lv_obj_get_child_count(obj);index++){
		lv_obj_t*child=lv_obj_get_child(obj,(int32_t)index);
		if(!lv_obj_check_type(child,&lv_label_class))return lv_obj_get_child(child,0);
	}
	return NULL;
}

lv_obj_t*aux_lv_xml_root(const aux_lv_xml_doc*doc){
	if(!doc){ errno=EINVAL;return NULL; }
	if(doc->is_closing||!doc->root_record||!doc->root_record->obj){
		errno=ENOENT;return NULL;
	}
	return doc->root_record->obj;
}

int aux_lv_xml_set_event(
	aux_lv_xml_doc*doc,aux_lv_xml_event_fn event,void*opaque
){
	if(!doc||doc->is_closing){ errno=EINVAL;return -1; }
	doc->event=event;
	doc->event_opaque=opaque;
	return 0;
}

int aux_lv_xml_set_closing(
	aux_lv_xml_doc*doc,aux_lv_xml_closing_fn closing,void*opaque
){
	if(!doc||doc->is_closing){ errno=EINVAL;return -1; }
	doc->closing=closing;
	doc->closing_opaque=opaque;
	return 0;
}

int aux_lv_xml_set_finalized(
	aux_lv_xml_doc*doc,aux_lv_xml_finalized_fn finalized,void*opaque
){
	if(!doc||doc->is_closing||doc->finalizing){errno=EINVAL;return -1;}
	doc->finalized=finalized;
	doc->finalized_opaque=opaque;
	return 0;
}

static xml_subject*xml_subject_get(aux_lv_xml_doc*doc,const char*name){
	if(!doc||!name){ errno=EINVAL;return NULL; }
	if(!name[0]){ errno=EINVAL;return NULL; }
	if(doc->is_closing){ errno=ENOENT;return NULL; }
	if(!doc->subjects){ errno=ENOENT;return NULL; }
	xml_subject*subject=xml_subject_find(doc,name);
	if(!subject)errno=ENOENT;
	return subject;
}

int aux_lv_xml_subject_get_type(
	const aux_lv_xml_doc*doc,const char*name,
	enum aux_lv_xml_subject_type*type
){
	xml_subject*subject;
	if(!doc||!name||!type){ errno=EINVAL;return -1; }
	if(!name[0]){ errno=EINVAL;return -1; }
	if(doc->is_closing){ errno=ENOENT;return -1; }
	if(!(subject=xml_subject_find(doc,name))){ errno=ENOENT;return -1; }
	*type=subject->type==XML_SUBJECT_INT?
		AUX_LV_XML_SUBJECT_INT:AUX_LV_XML_SUBJECT_STRING;
	return 0;
}

int aux_lv_xml_subject_attach(aux_lv_xml_doc*doc,const char*name){
	xml_subject*subject=xml_subject_get(doc,name);
	if(!subject)return -1;
	if(subject->display_attached){ errno=EEXIST;return -1; }
	if(!subject->text_bindings||subject->write_bindings){ errno=ENOTSUP;return -1; }
	subject->display_attached=true;
	return 0;
}

int aux_lv_xml_subject_detach(aux_lv_xml_doc*doc,const char*name){
	xml_subject*subject=xml_subject_get(doc,name);
	if(!subject)return -1;
	if(!subject->display_attached){errno=ENOENT;return -1;}
	subject->display_attached=false;
	return 0;
}

bool aux_lv_xml_object_display_attached(
	const aux_lv_xml_doc*doc,const lv_obj_t*obj
){
	xml_object*object;
	if(!doc||!obj){errno=EINVAL;return false;}
	if(doc->is_closing){errno=ENOENT;return false;}
	if(!(object=xml_object_find_obj(doc,obj))){errno=ENOENT;return false;}
	for(xml_binding*binding=doc->bindings;binding;binding=binding->next)
		if(binding->target==object&&binding->subject&&
		   !binding->write&&binding->subject->display_attached)return true;
	return false;
}

int aux_lv_xml_subject_reset(aux_lv_xml_doc*doc,const char*name){
	xml_subject*subject=xml_subject_get(doc,name);
	if(!subject)return -1;
	if(subject->type==XML_SUBJECT_INT)
		lv_subject_set_int(&subject->subject,subject->fallback_int);
	else lv_subject_copy_string(&subject->subject,subject->fallback);
	return 0;
}

int aux_lv_xml_subject_set_int(
	aux_lv_xml_doc*doc,const char*name,int64_t value
){
	xml_subject*subject=xml_subject_get(doc,name);
	if(!subject)return -1;
	if(subject->type!=XML_SUBJECT_INT){
		(void)aux_lv_xml_subject_reset(doc,name);errno=EINVAL;return -1;
	}
	if(value<INT32_MIN||value>INT32_MAX){
		int error=ERANGE;(void)aux_lv_xml_subject_reset(doc,name);errno=error;return -1;
	}
	lv_subject_set_int(&subject->subject,(int32_t)value);
	return 0;
}

int aux_lv_xml_subject_set_string(
	aux_lv_xml_doc*doc,const char*name,const char*value,size_t length
){
	xml_subject*subject=xml_subject_get(doc,name);
	char buffer[XML_STRING_MAX];
	int error;
	if(!subject)return -1;
	if(subject->type!=XML_SUBJECT_STRING){
		(void)aux_lv_xml_subject_reset(doc,name);errno=EINVAL;return -1;
	}
	if(!value){ error=EINVAL;goto invalid; }
	if(length>=XML_STRING_MAX){ error=E2BIG;goto invalid; }
	if(memchr(value,0,length)){ error=EILSEQ;goto invalid; }
	if(!xml_utf8_valid(value,length)){ error=EILSEQ;goto invalid; }
	memcpy(buffer,value,length);buffer[length]=0;
	lv_subject_copy_string(&subject->subject,buffer);
	return 0;
invalid:
	(void)aux_lv_xml_subject_reset(doc,name);errno=error;return -1;
}

void aux_lv_xml_close(aux_lv_xml_doc*doc){
	if(!doc)return;
	if(doc->is_closing){
		if(!doc->callback_depth)xml_doc_finalize(doc);
		return;
	}
	doc->is_closing=true;
	if(doc->closing)doc->closing(doc->closing_opaque);
	if(!doc->callback_depth)xml_doc_finalize(doc);
}

lv_obj_t *aux_lv_xml_create_child(
	aux_lv_xml_doc *doc, lv_obj_t *parent,
	const char *tag, const char *name
)
{
	enum xml_widget_kind kind;
	xml_parser_state state = {.doc = doc, .path = "<dynamic>"};
	xml_object *record = NULL;

	if (!doc || doc->is_closing || !parent || !tag) {
		errno = EINVAL;
		return NULL;
	}
	record = xml_object_find_obj(doc, parent);
	if (!record) {
		errno = ENOENT;
		return NULL;
	}
	state.scope = record->scope;
	record = NULL;
	if (xml_parse_kind(tag, &kind) < 0)
		return NULL;
	if (name && !name[0])
		name = NULL;
	if (xml_create_object(&state, parent, false, name,
			      kind, tag, NULL, &record) < 0)
		return NULL;
	return record ? record->obj : NULL;
}

int aux_lv_xml_remove(aux_lv_xml_doc *doc, lv_obj_t *obj)
{
	const xml_object *item;

	if (!doc || doc->is_closing || !obj) {
		errno = EINVAL;
		return -1;
	}
	if (obj == doc->root) {
		errno = EPERM;
		return -1;
	}
	item = xml_object_find_obj(doc, obj);
	if (!item) {
		errno = ENOENT;
		return -1;
	}
	/* An instance belongs to the list that made it. */
	if (item->scope == item) {
		errno = EPERM;
		return -1;
	}
	lv_obj_delete(obj);
	return 0;
}

int aux_lv_xml_clear(aux_lv_xml_doc *doc, lv_obj_t *parent)
{
	if (!doc || doc->is_closing || !parent) {
		errno = EINVAL;
		return -1;
	}
	if (!aux_lv_xml_contains(doc, parent)) {
		errno = ENOENT;
		return -1;
	}
	if (xml_is_app_bar(doc, parent))
		aux_m3_app_bar_clear(parent);
	else
		lv_obj_clean(parent);
	return 0;
}

static int xml_event_set_data(xml_event *item, const char *user_data)
{
	char *copy = NULL;

	if (!strcmp(item->user_data ? item->user_data : "", user_data ? user_data : ""))
		return 0;
	if (item->busy) {
		errno = EBUSY;
		return -1;
	}
	if (user_data && user_data[0] &&
	    xml_text_dup(user_data, &copy, XML_TEXT_MAX) < 0)
		return -1;
	free(item->user_data);
	item->user_data = copy;
	return 0;
}

int aux_lv_xml_attach_event(
	aux_lv_xml_doc *doc, lv_obj_t *obj, const char *trigger,
	const char *callback, const char *user_data
)
{
	xml_object *target;
	xml_event *item;
	lv_event_code_t code;
	char *cb_copy = NULL, *tr_copy = NULL, *ud_copy = NULL;

	if (!doc || doc->is_closing || !obj || !trigger || !callback ||
	    !callback[0]) {
		errno = EINVAL;
		return -1;
	}
	target = xml_object_find_obj(doc, obj);
	if (!target) {
		errno = ENOENT;
		return -1;
	}
	code = xml_event_code(trigger);
	if (code == LV_EVENT_LAST) {
		errno = EINVAL;
		return -1;
	}
	/* A row bound again asks again; only its data is new. */
	for (item = doc->events; item; item = item->next)
		if (item->target == target && item->code == code &&
		    !strcmp(item->callback, callback))
			return xml_event_set_data(item, user_data);
	if (!xml_event_room(doc, target)) {
		errno = E2BIG;
		return -1;
	}
	if (xml_text_dup(callback, &cb_copy, XML_STRING_MAX) < 0 ||
	    xml_text_dup(trigger, &tr_copy, XML_STRING_MAX) < 0 ||
	    (user_data && user_data[0] &&
	     xml_text_dup(user_data, &ud_copy, XML_TEXT_MAX) < 0)) {
		int saved = errno;

		free(cb_copy);
		free(tr_copy);
		free(ud_copy);
		errno = saved;
		return -1;
	}
	item = calloc(1, sizeof(*item));
	if (!item) {
		free(cb_copy);
		free(tr_copy);
		free(ud_copy);
		errno = ENOMEM;
		return -1;
	}
	*item = (xml_event){
		.target = target,
		.callback = cb_copy,
		.trigger = tr_copy,
		.user_data = ud_copy,
		.code = code,
	};
	if (!lv_obj_add_event_cb(aux_lv_xml_control(doc, target->obj),
				 xml_event_dispatch, code, item)) {
		free(cb_copy);
		free(tr_copy);
		free(ud_copy);
		free(item);
		errno = ENOMEM;
		return -1;
	}
	item->next = doc->events;
	doc->events = item;
	return 0;
}
