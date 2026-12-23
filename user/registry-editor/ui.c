/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"registry-editor.h"
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<endian.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static void registry_render_async(void*opaque);
static void registry_lists_async(void*opaque);

static void registry_tree_pressed(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index;
	if(aux_m3_recycler_item(item,&index,&app->tree_press_key,
		&app->tree_press_ticket)==0)app->tree_press_holder=item;
	else app->tree_press_holder=NULL;
}

static void registry_value_pressed(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index;
	if(aux_m3_recycler_item(item,&index,&app->value_press_key,
		&app->value_press_ticket)==0)app->value_press_holder=item;
	else app->value_press_holder=NULL;
}

static bool registry_tree_press_valid(
	registry_editor_app*app,lv_obj_t*item,uint64_t key,uint64_t ticket
){
	if(!app->tree_press_holder)
		return ticket&&aux_m3_recycler_ticket_valid(item,ticket);
	return app->tree_press_holder==item&&app->tree_press_key==key&&
		app->tree_press_ticket==ticket&&aux_m3_recycler_ticket_valid(item,ticket);
}

static bool registry_value_press_valid(
	registry_editor_app*app,lv_obj_t*item,uint64_t key,uint64_t ticket
){
	if(!app->value_press_holder)
		return ticket&&aux_m3_recycler_ticket_valid(item,ticket);
	return app->value_press_holder==item&&app->value_press_key==key&&
		app->value_press_ticket==ticket&&aux_m3_recycler_ticket_valid(item,ticket);
}

static void registry_clear_refs(registry_editor_app*app){
	for(size_t i=0;i<app->key_count;i++)free(app->keys[i].path),free(app->keys[i].name);
	free(app->keys),app->keys=NULL,app->key_count=0;
	for(size_t i=0;i<app->value_count;i++)free(app->values[i].name);
	free(app->values),app->values=NULL,app->value_count=0;
}

static uint64_t registry_identity(const char*prefix,const char*path,const char*name){
	uint64_t hash=UINT64_C(0xcbf29ce484222325);
	for(const char*text=prefix;*text;text++)hash=(hash^(unsigned char)*text)*UINT64_C(0x100000001b3);
	for(const char*text=path;*text;text++)hash=(hash^(unsigned char)*text)*UINT64_C(0x100000001b3);
	hash=(hash^0xffU)*UINT64_C(0x100000001b3);
	for(const char*text=name;*text;text++)hash=(hash^(unsigned char)*text)*UINT64_C(0x100000001b3);
	return hash?:1;
}

static uint64_t registry_key_id(registry_editor_app*app,const char*path,const char*name,bool value){
	uint64_t key=registry_identity(value?"value":"key",path,name);
	for(;;key++){
		bool used=false;
		if(value)for(size_t i=0;i<app->value_count;i++)if(app->values[i].key==key){
			used=true;break;
		}
		if(!value)for(size_t i=0;i<app->key_count;i++)if(app->keys[i].key==key){
			used=true;break;
		}
		if(!used)return key;
	}
}

int registry_editor_open(registry_editor_app*app,const char*path){
	hive_node_h root;
	char*selected,*copy;
	regedit_hive next;
	if(!app||!path||!path[0])return -(errno=EINVAL);
	if(regedit_open(&next,path,false)<0)return -1;
	if(!(root=hivex_root(next.hive))||
		!(selected=regedit_key_path(&next,root))){regedit_close(&next);return -1;}
	if(!(copy=strdup(path))){
		free(selected),regedit_close(&next);
		return -1;
	}
	if(app->pending)(void)lv_async_call_cancel(registry_render_async,app),app->pending=false;
	if(app->lists_pending)(void)lv_async_call_cancel(registry_lists_async,app),app->lists_pending=false;
	aux_m3_recycler_destroy(app->tree_recycler);
	aux_m3_recycler_destroy(app->value_recycler);
	app->tree_recycler=NULL,app->value_recycler=NULL;
	if(app->open)regedit_close(&app->hive);
	registry_clear_refs(app);
	free(app->selected),free(app->path);
	app->hive=next,app->selected=selected,app->path=copy;
	app->open=true,app->status[0]=0,app->child_page=0;
	if(++app->epoch==0)app->epoch=1;
	return 0;
}

int registry_editor_init(registry_editor_app*app,const char*path){
	if(!app)return -(errno=EINVAL);
	memset(app,0,sizeof(*app));
	return path?registry_editor_open(app,path):0;
}

void registry_editor_destroy(registry_editor_app*app){
	if(!app)return;
	app->screen=NULL;
	if(app->dialog)aux_lv_dialog_close(app->dialog);
	free(app->dialog_context),app->dialog_context=NULL;
	if(app->pending)(void)lv_async_call_cancel(registry_render_async,app);
	if(app->lists_pending)(void)lv_async_call_cancel(registry_lists_async,app);
	app->pending=false,app->lists_pending=false;
	aux_m3_recycler_destroy(app->tree_recycler);
	aux_m3_recycler_destroy(app->value_recycler);
	registry_clear_refs(app);
	if(app->open)regedit_close(&app->hive);
	free(app->selected),free(app->path),free(app->edit_name);
	memset(app,0,sizeof(*app));
}

static int registry_add_key(registry_editor_app*app,hive_node_h node,unsigned depth){
	char*path,*name;
	registry_key_ref*next;
	if(!(path=regedit_key_path(&app->hive,node)))return -1;
	if(!(name=hivex_node_name(app->hive.hive,node))){free(path);return -1;}
	if(!(next=realloc(app->keys,(app->key_count+1)*sizeof(*next)))){
		free(path),free(name);
		return -1;
	}
	app->keys=next,app->keys[app->key_count++]=(registry_key_ref){
		.path=path,.name=name,.depth=depth,
		.key=registry_key_id(app,path,name,false),
	};
	return 0;
}

static int registry_load_keys(registry_editor_app*app){
	hive_node_h node,*children,*ancestors=NULL,root;
	size_t count=0;
	if(!app->open)return 0;
	node=regedit_node(&app->hive,app->selected,false);
	if(!node)return -1;
	root=hivex_root(app->hive.hive);
	for(hive_node_h ancestor=node;ancestor;){
		if(count==512){free(ancestors);return -(errno=ELOOP);}
		for(size_t index=0;index<count;index++)
			if(ancestors[index]==ancestor){free(ancestors);return -(errno=ELOOP);}
		hive_node_h*next=realloc(ancestors,(count+1)*sizeof(*next));
		if(!next){free(ancestors);return -1;}
		ancestors=next,ancestors[count++]=ancestor;
		if(ancestor==root)break;
		hive_node_h parent=hivex_node_parent(app->hive.hive,ancestor);
		if(!parent||parent==ancestor){free(ancestors);return -1;}
		ancestor=parent;
	}
	for(size_t index=count;index>0;index--)
		if(registry_add_key(app,ancestors[index-1],(unsigned)(count-index))<0){
			free(ancestors);return -1;
		}
	free(ancestors);
	if(!(children=hivex_node_children(app->hive.hive,node)))return -1;
	app->child_count=0;
	while(children[app->child_count])app->child_count++;
	if(app->child_page>=app->child_count)app->child_page=0;
	for(size_t index=app->child_page;index<app->child_count&&index<app->child_page+128;index++)
		if(registry_add_key(app,children[index],(unsigned)count)<0){free(children);return -1;}
	free(children);
	return 0;
}

static bool registry_numeric_type(hive_type type){
	return type==hive_t_REG_DWORD||type==hive_t_REG_DWORD_BIG_ENDIAN||
		type==hive_t_REG_QWORD;
}

static int registry_base_value(registry_number_base base){
	switch(base){
	case REGISTRY_BASE_OCTAL:return 8;
	case REGISTRY_BASE_DECIMAL:return 10;
	case REGISTRY_BASE_HEXADECIMAL:return 16;
	}
	return 0;
}

static char*registry_number_text(
	uint64_t value,registry_number_base base,bool wide
){
	char buffer[40];
	int result;
	if(wide)switch(base){
	case REGISTRY_BASE_OCTAL:
		result=snprintf(buffer,sizeof(buffer),"%llo",
			(unsigned long long)value);
	break;
	case REGISTRY_BASE_DECIMAL:
		result=snprintf(buffer,sizeof(buffer),"%llu",
			(unsigned long long)value);
	break;
	case REGISTRY_BASE_HEXADECIMAL:
		result=snprintf(buffer,sizeof(buffer),"0x%016llx",
			(unsigned long long)value);
	break;
	default:return NULL;
	}else switch(base){
	case REGISTRY_BASE_OCTAL:
		result=snprintf(buffer,sizeof(buffer),"%o",(unsigned)value);
	break;
	case REGISTRY_BASE_DECIMAL:
		result=snprintf(buffer,sizeof(buffer),"%u",(unsigned)value);
	break;
	case REGISTRY_BASE_HEXADECIMAL:
		result=snprintf(buffer,sizeof(buffer),"0x%08x",(unsigned)value);
	break;
	default:return NULL;
	}
	if(result<0||(size_t)result>=sizeof(buffer))return NULL;
	return strdup(buffer);
}

static char*registry_binary_text(const void*data,size_t length){
	const uint8_t*bytes=data;
	char*text,*cursor;
	if(!(text=malloc(length*3+1)))return NULL;
	cursor=text;
	for(size_t index=0;index<length;index++){
		if(index)*cursor++=' ';
		cursor+=sprintf(cursor,"%02x",bytes[index]);
	}
	*cursor=0;
	return text;
}

static char*registry_multi_edit_text(hive_h*hive,hive_value_h value){
	size_t length=0,used=0;
	char*data,*quoted,*text;
	if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
	quoted=regedit_multi_text(data,length);
	free(data);
	if(!quoted)return NULL;
	if(!(text=malloc(strlen(quoted)+1))){
		free(quoted);
		return NULL;
	}
	for(const char*cursor=quoted;*cursor;){
		if(*cursor++!='"'){
			free(text),free(quoted);
			return errno=EINVAL,NULL;
		}
		while(*cursor&&*cursor!='"'){
			char character=*cursor++;
			if(character=='\\')switch(*cursor++){
			case 'n':character='\n';break;
			case 'r':character='\r';break;
			case 't':character='\t';break;
			case '\\':character='\\';break;
			case '"':character='"';break;
			default:
				free(text),free(quoted);
				return errno=EINVAL,NULL;
			}
			text[used++]=character;
		}
		if(*cursor++!='"'){
			free(text),free(quoted);
			return errno=EINVAL,NULL;
		}
		text[used++]='\n';
		if(*cursor=='\n')cursor++;
	}
	if(used&&text[used-1]=='\n')used--;
	text[used]=0;
	free(quoted);
	return text;
}

static char*registry_value_edit_text(
	hive_h*hive,hive_value_h value,hive_type type,registry_number_base base
){
	size_t length=0;
	char*data;
	int32_t dword;
	int64_t qword;
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		return hivex_value_string(hive,value);
	case hive_t_REG_MULTI_SZ:
		return registry_multi_edit_text(hive,value);
	case hive_t_REG_DWORD:
	case hive_t_REG_DWORD_BIG_ENDIAN:
		errno=0,dword=hivex_value_dword(hive,value);
		if(dword<0&&errno)return NULL;
		return registry_number_text((uint32_t)dword,base,false);
	case hive_t_REG_QWORD:
		errno=0,qword=hivex_value_qword(hive,value);
		if(qword<0&&errno)return NULL;
		return registry_number_text((uint64_t)qword,base,true);
	default:
		if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
		char*text=registry_binary_text(data,length);
		free(data);
		return text;
	}
}

static int registry_parse_number(
	const char*text,int base,uint64_t*value
){
	char*end;
	unsigned long long number;
	if(!text||!text[0]||text[0]=='-'||!value)return -(errno=EINVAL);
	errno=0,number=strtoull(text,&end,base);
	if(errno||end==text||*end)return -(errno=EINVAL);
	*value=number;
	return 0;
}

static int registry_set_number(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,registry_number_base base,const char*text
){
	uint64_t number;
	if(registry_parse_number(text,registry_base_value(base),&number)<0)return -1;
	switch(type){
	case hive_t_REG_DWORD:{
		uint32_t value;
		if(number>UINT32_MAX)return -(errno=ERANGE);
		value=htole32((uint32_t)number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	case hive_t_REG_DWORD_BIG_ENDIAN:{
		uint32_t value;
		if(number>UINT32_MAX)return -(errno=ERANGE);
		value=htobe32((uint32_t)number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	case hive_t_REG_QWORD:{
		uint64_t value=htole64(number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	default:return -(errno=EINVAL);
	}
}

static int registry_set_multi_text(
	regedit_hive*hive,const char*path,const char*name,const char*text
){
	static const char empty[]={0,0};
	const char*cursor=text;
	char*buffer,*out;
	size_t length=strlen(text);
	if(!length)return regedit_set_value(
		hive,path,name,hive_t_REG_MULTI_SZ,empty,sizeof(empty));
	if(!(buffer=malloc(length*3+8)))return -1;
	out=buffer;
	for(;;){
		const char*end=strchr(cursor,'\n');
		size_t item=end?(size_t)(end-cursor):strlen(cursor);
		*out++='"';
		for(size_t index=0;index<item;index++){
			const char*escape=NULL;
			switch(cursor[index]){
			case '\\':escape="\\\\";break;
			case '"':escape="\\\"";break;
			case '\r':escape="\\r";break;
			case '\t':escape="\\t";break;
			}
			if(escape){
				*out++=escape[0],*out++=escape[1];
			}else *out++=cursor[index];
		}
		*out++='"';
		if(!end)break;
		*out++='\n',cursor=end+1;
	}
	*out=0;
	int result=regedit_set_text(
		hive,path,name,hive_t_REG_MULTI_SZ,buffer);
	int saved=errno;
	free(buffer),errno=saved;
	return result;
}

static void registry_value_summary(
	hive_h*hive,hive_value_h value,hive_type type,
	char*text,size_t size
){
	char*string=NULL;
	if(!value){text[0]=0;return;}
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		if((string=hivex_value_string(hive,value)))
			snprintf(text,size,"%s",string);
		free(string);
	break;
	case hive_t_REG_DWORD:
		snprintf(text,size,"0x%08x",(uint32_t)hivex_value_dword(hive,value));
	break;
	case hive_t_REG_QWORD:
		snprintf(text,size,"0x%016llx",(unsigned long long)hivex_value_qword(hive,value));
	break;
	default:{
		size_t length=0,used=0;
		char*data=hivex_value_value(hive,value,NULL,&length);
		text[0]=0;
		for(size_t i=0;data&&i<length&&i<12;i++)
			used+=(size_t)snprintf(text+used,size>used?size-used:0,
				"%s%02x",i?" ":"",(uint8_t)data[i]);
		free(data);
		if(length>12&&used<size)snprintf(text+used,size-used," ...");
	}break;
	}
}

static int registry_load_values(registry_editor_app*app){
	if(!app->open)return 0;
	hive_node_h node=regedit_node(&app->hive,app->selected,false);
	hive_value_h*values;
	if(!node)return -1;
	if(!(values=hivex_node_values(app->hive.hive,node)))return 0;
	for(size_t i=0;values[i];i++){
		registry_value_ref*next,*ref;
		char*name=hivex_value_key(app->hive.hive,values[i]);
		hive_type type;
		if(!name||hivex_value_type(app->hive.hive,values[i],&type,NULL)<0){
			free(name),free(values);
			return -1;
		}
		if(!(next=realloc(app->values,(app->value_count+1)*sizeof(*next)))){
			free(name),free(values);
			return -1;
		}
		app->values=next,ref=&app->values[app->value_count++];
		memset(ref,0,sizeof(*ref));
		ref->name=name,ref->type=type,ref->value=values[i];
		ref->key=registry_key_id(app,app->selected,name,true);
	}
	free(values);
	return 0;
}

static void registry_render_async(void*opaque){
	registry_editor_app*app=opaque;
	app->pending=false;
	if(app->screen&&lv_obj_is_valid(app->screen))
		registry_editor_build(app->screen,app);
}

static void registry_lists_async(void*opaque){
	registry_editor_app*app=opaque;
	app->lists_pending=false;
	if(app->screen&&lv_obj_is_valid(app->screen))
		(void)registry_editor_reload(app);
}

static void registry_schedule_lists(registry_editor_app*app){
	if(app->lists_pending)return;
	app->lists_pending=true;
	lv_async_call(registry_lists_async,app);
}

static void registry_schedule(registry_editor_app*app){
	if(app->lists_pending){
		(void)lv_async_call_cancel(registry_lists_async,app);
		app->lists_pending=false;
	}
	if(app->pending)return;
	app->pending=true;
	lv_async_call(registry_render_async,app);
}

static void registry_select_key(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index;
	uint64_t key;
	uint64_t ticket;
	if(aux_m3_recycler_item(item,&index,&key,&ticket)||
		!registry_tree_press_valid(app,item,key,ticket)||index>=app->key_count||
		app->keys[index].key!=key)return;
	app->tree_press_holder=NULL;
	char*path=strdup(app->keys[index].path);
	if(!path)return;
	free(app->selected),app->selected=path,app->child_page=0;
	app->selected_value=0;
	registry_schedule_lists(app);
}

static void registry_select_value(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index;
	uint64_t key;
	uint64_t ticket;
	if(!aux_m3_recycler_item(item,&index,&key,&ticket)&&
		registry_value_press_valid(app,item,key,ticket)&&index<app->value_count&&
		app->values[index].key==key)app->selected_value=index;
}

static void registry_edit_value(lv_event_t*event);
static bool registry_new_key_save(registry_editor_app*app);
static bool registry_new_value_save(registry_editor_app*app);
static bool registry_io_save(registry_editor_app*app);
static bool registry_edit_save(registry_editor_app*app);

typedef struct registry_dialog_build{
	registry_editor_app*app;
	const char*label;
	const char*initial;
	bool second;
	registry_dialog_kind kind;
}registry_dialog_build;

static void registry_dialog_build_content(lv_obj_t*content,void*opaque){
	registry_dialog_build*build=opaque;
	registry_editor_app*app=build->app;
	app->input=aux_m3_text_field_input(aux_m3_text_field(content,build->label,NULL));
	if(build->initial)lv_textarea_set_text(app->input,build->initial);
	app->second_input=NULL;
	if(build->second){
		app->second_input=aux_m3_text_field_input(aux_m3_text_field(content,
			build->kind==REGISTRY_DIALOG_IMPORT||build->kind==REGISTRY_DIALOG_EXPORT?
			_("Registry prefix"):_("Value"),NULL));
		lv_textarea_set_max_length(app->second_input,65535);
		if(build->kind==REGISTRY_DIALOG_IMPORT||build->kind==REGISTRY_DIALOG_EXPORT)
			lv_textarea_set_text(app->second_input,app->hive.prefix?:"");
	}
}

typedef struct registry_edit_dialog_build{
	registry_editor_app*app;
	const char*text;
}registry_edit_dialog_build;

static void registry_edit_base_changed(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	registry_number_base next;
	const char*value;
	uint64_t number;
	char*text;
	if(!app->second_input||!app->edit_base)return;
	next=(registry_number_base)lv_dropdown_get_selected(app->edit_base);
	if(next==app->edit_base_value)return;
	value=lv_textarea_get_text(app->second_input);
	if(!value[0]){app->edit_base_value=next;return;}
	if(registry_parse_number(value,registry_base_value(app->edit_base_value),
		&number)<0||(app->edit_type!=hive_t_REG_QWORD&&
		number>UINT32_MAX)){
		lv_dropdown_set_selected(app->edit_base,(uint16_t)app->edit_base_value);
		return;
	}
	if(!(text=registry_number_text(number,next,
		app->edit_type==hive_t_REG_QWORD)))return;
	lv_textarea_set_text(app->second_input,text);
	free(text);
	app->edit_base_value=next;
}

static void registry_edit_dialog_build_content(lv_obj_t*content,void*opaque){
	registry_edit_dialog_build*build=opaque;
	registry_editor_app*app=build->app;
	lv_obj_t*field;
	app->input=aux_m3_text_field_input(
		aux_m3_text_field(content,_("Value name"),NULL));
	lv_textarea_set_max_length(app->input,65535);
	lv_textarea_set_text(app->input,app->edit_name?:"");
	app->edit_base=NULL;
	if(registry_numeric_type(app->edit_type)){
		char options[64];
		aux_m3_text(content,AUX_M3_TEXT_LABEL,_("Number base"));
		app->edit_base=lv_dropdown_create(content);
		snprintf(options,sizeof(options),"%s\n%s\n%s",
			_("Octal"),_("Decimal"),_("Hexadecimal"));
		lv_dropdown_set_options(app->edit_base,options);
		lv_dropdown_set_selected(app->edit_base,
			(uint16_t)app->edit_base_value);
		lv_obj_set_width(app->edit_base,LV_PCT(100));
		lv_obj_add_event_cb(app->edit_base,registry_edit_base_changed,
			LV_EVENT_VALUE_CHANGED,app);
	}
	field=aux_m3_text_field(content,
		app->edit_type==hive_t_REG_MULTI_SZ?_("Strings, one per line"):
		regedit_type_name(app->edit_type),NULL);
	app->second_input=aux_m3_text_field_input(field);
	lv_textarea_set_max_length(app->second_input,65535);
	lv_textarea_set_one_line(app->second_input,
		registry_numeric_type(app->edit_type));
	if(!registry_numeric_type(app->edit_type))
		lv_obj_set_height(app->second_input,aux_m3_dp(160));
	lv_textarea_set_text(app->second_input,build->text?:"");
}

static int32_t registry_value_height(size_t index,uint64_t key,void*opaque){
	(void)index,(void)key,(void)opaque;
	return aux_m3_dp(72);
}

static uint64_t registry_value_key(size_t index,void*opaque){
	registry_editor_app*app=opaque;
	return index<app->value_count?app->values[index].key:0;
}

static int registry_value_find(uint64_t key,size_t*index,void*opaque){
	registry_editor_app*app=opaque;
	for(size_t i=0;i<app->value_count;i++)if(app->values[i].key==key){
		if(index)*index=i;
		return 0;
	}
	return -(errno=ENOENT);
}

static lv_obj_t*registry_value_create(lv_obj_t*parent,void*opaque){
	registry_editor_app*app=opaque;
	lv_obj_t*item=aux_m3_list_item(parent,NULL,"","");
	if(item){
		(void)aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,registry_select_value,LV_EVENT_CLICKED,app);
		lv_obj_add_event_cb(item,registry_edit_value,LV_EVENT_CLICKED,app);
		lv_obj_add_event_cb(item,registry_value_pressed,LV_EVENT_PRESSED,app);
		lv_group_remove_obj(item);
	}
	return item;
}

static int registry_value_bind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	registry_editor_app*app=opaque;
	char supporting[REGISTRY_NAME_MAX+220];
	if(index>=app->value_count||app->values[index].key!=key)return -(errno=EAGAIN);
	if(!app->values[index].summary_loaded){
		registry_value_summary(app->hive.hive,app->values[index].value,
			app->values[index].type,app->values[index].summary,
			sizeof(app->values[index].summary));
		app->values[index].summary_loaded=true;
	}
	snprintf(supporting,sizeof(supporting),"%s  %s",
		regedit_type_name(app->values[index].type),app->values[index].summary);
	aux_m3_list_item_set_headline(item,
		app->values[index].name[0]?app->values[index].name:"(Default)");
	aux_m3_list_item_set_supporting(item,supporting);
	(void)aux_lv_set_accessible_name(item,supporting);
	(void)ticket;
	return 0;
}

static void registry_value_unbind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	(void)index,(void)key,(void)ticket,(void)opaque;
	if(item){
		aux_m3_list_item_set_headline(item,"");
		aux_m3_list_item_set_supporting(item,NULL);
		(void)aux_lv_set_accessible_name(item,NULL);
	}
}

static void registry_value_destroy(lv_obj_t*item,void*opaque){
	(void)item,(void)opaque;
}

static uint64_t registry_tree_key(size_t index,void*opaque){
	registry_editor_app*app=opaque;
	return index<app->key_count?app->keys[index].key:0;
}

static int registry_tree_find(uint64_t key,size_t*index,void*opaque){
	registry_editor_app*app=opaque;
	for(size_t i=0;i<app->key_count;i++)if(app->keys[i].key==key){
		if(index)*index=i;
		return 0;
	}
	return -(errno=ENOENT);
}

static lv_obj_t*registry_tree_create(lv_obj_t*parent,void*opaque){
	registry_editor_app*app=opaque;
	lv_obj_t*item=aux_m3_list_item(parent,LV_SYMBOL_DIRECTORY,"","");
	if(item){
		lv_obj_add_event_cb(item,registry_select_key,LV_EVENT_CLICKED,app);
		lv_obj_add_event_cb(item,registry_tree_pressed,LV_EVENT_PRESSED,app);
		lv_group_remove_obj(item);
	}
	return item;
}

static int registry_tree_bind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	registry_editor_app*app=opaque;
	registry_key_ref*ref;
	(void)ticket;
	if(index>=app->key_count||app->keys[index].key!=key)return -(errno=EAGAIN);
	ref=&app->keys[index];
	aux_m3_list_item_set_headline(item,ref->name[0]?ref->name:"/");
	aux_m3_list_item_set_supporting(item,ref->path);
	lv_obj_set_style_pad_left(item,aux_m3_dp(12+(int32_t)(ref->depth>8?8:ref->depth)*12),0);
	aux_m3_list_item_set_selected(item,app->selected&&!strcmp(ref->path,app->selected));
	return 0;
}

static void registry_tree_unbind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	(void)index,(void)key,(void)ticket,(void)opaque;
	if(item){
		aux_m3_list_item_set_headline(item,"");
		aux_m3_list_item_set_supporting(item,NULL);
		aux_m3_list_item_set_selected(item,false);
		(void)aux_lv_set_accessible_name(item,NULL);
	}
}

static void registry_tree_destroy(lv_obj_t*item,void*opaque){
	(void)item,(void)opaque;
}

static aux_m3_recycler_model registry_tree_model(registry_editor_app*app){
	return (aux_m3_recycler_model){
		.count=app->key_count,.epoch=app->epoch,.revision=app->revision,
		.min_height=aux_m3_dp(56),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=0,.layout_revision=1,
		.key_at=registry_tree_key,.find=registry_tree_find,
		.create=registry_tree_create,.bind=registry_tree_bind,
		.unbind=registry_tree_unbind,.destroy=registry_tree_destroy,.opaque=app,
	};
}

static aux_m3_recycler_model registry_value_model(registry_editor_app*app){
	return (aux_m3_recycler_model){
		.count=app->value_count,.epoch=app->epoch,.revision=app->revision,
		.min_height=aux_m3_dp(72),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=0,.layout_revision=1,
		.key_at=registry_value_key,.find=registry_value_find,.measure=registry_value_height,
		.create=registry_value_create,.bind=registry_value_bind,
		.unbind=registry_value_unbind,.destroy=registry_value_destroy,.opaque=app,
	};
}

static void registry_update_status(registry_editor_app*app){
	if(!app->status_label||!lv_obj_is_valid(app->status_label))return;
	lv_label_set_text(app->status_label,
		app->status[0]?app->status:(app->selected?app->selected:_("Open a hive to begin")));
}

int registry_editor_reload(registry_editor_app*app){
	registry_editor_app staged;
	registry_editor_app old_refs;
	uint64_t old_epoch,old_revision;
	size_t old_key_count,old_value_count,old_child_page,old_child_count,old_selected;
	int error,tree_result=0,value_result=0;
	aux_m3_recycler_model tree_model,value_model;
	if(!app)return -(errno=EINVAL);
	staged=*app;
	staged.keys=NULL,staged.key_count=0,staged.child_count=0;
	staged.values=NULL,staged.value_count=0;
	if(registry_load_keys(&staged)<0||registry_load_values(&staged)<0){
		error=errno;
		registry_clear_refs(&staged);
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot read hive"),strerror(error));
		registry_update_status(app);
		return -1;
	}
	old_refs=*app;
	old_epoch=app->epoch,old_revision=app->revision;
	old_key_count=app->key_count,old_value_count=app->value_count;
	old_child_page=app->child_page,old_child_count=app->child_count;
	old_selected=app->selected_value;
	app->keys=staged.keys,app->key_count=staged.key_count;
	app->child_count=staged.child_count,app->child_page=staged.child_page;
	app->values=staged.values,app->value_count=staged.value_count;
	staged.keys=NULL,staged.values=NULL;
	if(++app->epoch==0)app->epoch=1;
	if(++app->revision==0)app->revision=1;
	if(app->selected_value>=app->value_count)app->selected_value=0;
	tree_model=registry_tree_model(app),value_model=registry_value_model(app);
	if(app->tree_recycler)tree_result=aux_m3_recycler_set_model(
		app->tree_recycler,&tree_model);
	if(!tree_result&&app->value_recycler)value_result=aux_m3_recycler_set_model(
		app->value_recycler,&value_model);
	if(tree_result||value_result){
		registry_editor_app new_refs=*app;
		app->keys=old_refs.keys,app->key_count=old_key_count;
		app->values=old_refs.values,app->value_count=old_value_count;
		app->child_page=old_child_page,app->child_count=old_child_count;
		app->selected_value=old_selected;
		app->epoch=old_epoch,app->revision=old_revision;
		tree_model=registry_tree_model(app),value_model=registry_value_model(app);
		if(app->tree_recycler)(void)aux_m3_recycler_set_model(
			app->tree_recycler,&tree_model);
		if(app->value_recycler)(void)aux_m3_recycler_set_model(
			app->value_recycler,&value_model);
		registry_clear_refs(&new_refs);
		snprintf(app->status,sizeof(app->status),"%s: %s",
			tree_result?_("Cannot show keys"):_("Cannot show values"),strerror(errno));
		registry_update_status(app);
		return -1;
	}
	registry_clear_refs(&old_refs);
	registry_update_status(app);
	return 0;
}

typedef struct registry_dialog_context{
	registry_editor_app*app;
	aux_lv_dialog*dialog;
}registry_dialog_context;

static void registry_update_edit_action(registry_editor_app*app){
	if(!app->screen||!app->edit_button||!lv_obj_is_valid(app->edit_button))return;
	if(!app->open||app->dialog)
		lv_obj_add_state(app->edit_button,LV_STATE_DISABLED);
	else lv_obj_remove_state(app->edit_button,LV_STATE_DISABLED);
}

static void registry_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	registry_dialog_context*context=opaque;
	registry_editor_app*app=context->app;
	bool owner=app->dialog==context->dialog;
	(void)text,(void)response;
	if(app->dialog_context==context)app->dialog_context=NULL;
	if(owner){
		app->dialog=NULL,app->input=app->second_input=app->edit_base=NULL;
		free(app->edit_name),app->edit_name=NULL;
		app->dialog_kind=REGISTRY_DIALOG_NONE;
		registry_update_edit_action(app);
	}
	free(context);
}

static bool registry_dialog_submit(void*opaque){
	registry_dialog_context*context=opaque;
	registry_editor_app*app=context->app;
	if(!app->dialog)return false;
	if(app->dialog_kind==REGISTRY_DIALOG_NEW_KEY)return registry_new_key_save(app);
	if(app->dialog_kind==REGISTRY_DIALOG_NEW_VALUE)return registry_new_value_save(app);
	if(app->dialog_kind==REGISTRY_DIALOG_EDIT_VALUE)return registry_edit_save(app);
	return registry_io_save(app);
}

static void registry_dialog_ready(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	(void)aux_lv_dialog_complete(app->dialog,AUX_LV_DIALOG_ACCEPT);
}

static void open_edit_dialog(registry_editor_app*app,const char*text){
	registry_edit_dialog_build build={app,text};
	registry_dialog_context*context;
	if(app->dialog)return;
	if(!(context=malloc(sizeof(*context)))){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot open value dialog"),strerror(errno));
		free(app->edit_name),app->edit_name=NULL;
		app->dialog_kind=REGISTRY_DIALOG_NONE;
		registry_schedule(app);
		return;
	}
	*context=(registry_dialog_context){app,NULL};
	app->dialog_kind=REGISTRY_DIALOG_EDIT_VALUE;
	app->dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(app->screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=_("Edit value"),
			.cancel_label=_("Cancel"),
			.accept_label=_("Save"),.submit=registry_dialog_submit,
			.build=registry_edit_dialog_build_content,.build_opaque=&build,
		},registry_dialog_done,context
	);
	if(!app->dialog){
		free(context);
		free(app->edit_name),app->edit_name=NULL;
		app->edit_base=NULL,app->dialog_kind=REGISTRY_DIALOG_NONE;
		return;
	}
	context->dialog=app->dialog;
	app->dialog_context=context;
	registry_update_edit_action(app);
	lv_obj_add_event_cb(app->input,registry_dialog_ready,LV_EVENT_READY,app);
	if(app->second_input&&lv_textarea_get_one_line(app->second_input))
		lv_obj_add_event_cb(app->second_input,registry_dialog_ready,
			LV_EVENT_READY,app);
	lv_group_focus_obj(app->input);
}

static void open_input_dialog(
	registry_editor_app*app,registry_dialog_kind kind,
	const char*title,const char*label,const char*initial,bool second
){
	registry_dialog_build build={app,label,initial,second,kind};
	registry_dialog_context*context;
	if(app->dialog)return;
	if(!(context=malloc(sizeof(*context)))){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot open dialog"),strerror(errno));
		registry_schedule(app);
		return;
	}
	*context=(registry_dialog_context){app,NULL};
	app->dialog_kind=kind;
	app->dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(app->screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=title,
			.cancel_label=_("Cancel"),
			.accept_label=_("Save"),.submit=registry_dialog_submit,
			.build=registry_dialog_build_content,.build_opaque=&build,
		},registry_dialog_done,context
	);
	if(!app->dialog){
		free(context),app->dialog_kind=REGISTRY_DIALOG_NONE;
		return;
	}
	context->dialog=app->dialog;
	app->dialog_context=context;
	registry_update_edit_action(app);
	lv_textarea_set_max_length(app->input,65535);
	lv_obj_add_event_cb(app->input,registry_dialog_ready,LV_EVENT_READY,app);
	if(app->second_input)
		lv_obj_add_event_cb(app->second_input,registry_dialog_ready,LV_EVENT_READY,app);
	lv_group_focus_obj(app->input);
}

static int registry_commit(registry_editor_app*app){
	if(regedit_commit(&app->hive)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Commit failed"),strerror(errno));
		return -1;
	}
	app->status[0]=0;
	return 0;
}

static int registry_stage_hive(
	regedit_hive*source,regedit_hive*staged,char**temporary
){
	const char*directory=getenv("TMPDIR");
	char*path=NULL;
	hive_h*copy=NULL;
	int descriptor=-1,result=-1,saved;
	if(!directory||!*directory)directory="/tmp";
	if(asprintf(&path,"%s/registry-editor-edit.XXXXXX",directory)<0)return -1;
	if((descriptor=mkstemp(path))<0)goto done;
	close(descriptor),descriptor=-1;
	if(hivex_commit(source->hive,path,0)<0)goto done;
	if(!(copy=hivex_open(path,HIVEX_OPEN_WRITE)))goto done;
	*staged=*source;
	staged->hive=copy;
	*temporary=path;
	path=NULL,copy=NULL,result=0;
done:
	saved=errno;
	if(descriptor>=0)close(descriptor);
	if(copy)hivex_close(copy);
	if(path)unlink(path);
	free(path);
	errno=saved;
	return result;
}

static int registry_apply_edit(
	registry_editor_app*app,regedit_hive*hive,const char*name,const char*text
){
	if(registry_numeric_type(app->edit_type))
		return registry_set_number(hive,app->selected,name,
			app->edit_type,app->edit_base_value,text);
	if(app->edit_type==hive_t_REG_MULTI_SZ)
		return registry_set_multi_text(hive,app->selected,name,text);
	return regedit_set_text(hive,app->selected,name,
		app->edit_type,text);
}

static void registry_begin_edit(registry_editor_app*app,size_t index){
	hive_node_h node;
	char*text;
	if(!app->open||index>=app->value_count)return;
	if(app->dialog)return;
	if(!(node=regedit_node(&app->hive,app->selected,false)))return;
	app->selected_value=index;
	free(app->edit_name),app->edit_name=strdup(app->values[index].name);
	if(!app->edit_name)return;
	app->edit_type=app->values[index].type;
	app->edit_base_value=REGISTRY_BASE_DECIMAL;
	text=registry_value_edit_text(app->hive.hive,app->values[index].value,
		app->edit_type,app->edit_base_value);
	if(!text||strlen(text)>65535){
		if(text)free(text),errno=E2BIG;
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Invalid value"),strerror(errno));
		free(app->edit_name),app->edit_name=NULL;
		registry_schedule(app);
		return;
	}
	open_edit_dialog(app,text);
	free(text);
}

static void registry_edit_value(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index;
	uint64_t key;
	uint64_t ticket;
	if(aux_m3_recycler_item(item,&index,&key,&ticket)||
		!registry_value_press_valid(app,item,key,ticket)||index>=app->value_count||
		app->values[index].key!=key){
		/* A rejected release still ends its press; the next click may have none. */
		app->value_press_holder=NULL;
		return;
	}
	app->value_press_holder=NULL;
	registry_begin_edit(app,index);
}

static void registry_edit_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	registry_begin_edit(app,app->selected_value);
}

static bool registry_edit_save(registry_editor_app*app){
	const char*name=lv_textarea_get_text(app->input);
	const char*text=lv_textarea_get_text(app->second_input);
	regedit_hive staged={0};
	char*temporary=NULL;
	hive_node_h node;
	hive_h*old;
	bool renamed;
	int saved;
	if(!app->dialog||!app->input||!app->second_input||!app->edit_name)
		return false;
	if(!name||!text)return false;
	if(!(node=regedit_node(&app->hive,app->selected,false))){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot find key"),strerror(errno));
		return false;
	}
	renamed=strcmp(name,app->edit_name)!=0;
	if(strcasecmp(name,app->edit_name)&&
		hivex_node_get_value(app->hive.hive,node,name)){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Value already exists"),strerror(EEXIST));
		return false;
	}
	if(registry_stage_hive(&app->hive,&staged,&temporary)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot stage value"),strerror(errno));
		return false;
	}
	if(!regedit_node(&staged,app->selected,false)){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot find key"),strerror(errno));
		goto fail;
	}
	if(registry_apply_edit(app,&staged,name,text)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Invalid value"),strerror(errno));
		goto fail;
	}
	if(renamed&&strcasecmp(name,app->edit_name)&&
		regedit_delete_value(&staged,app->selected,app->edit_name)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot rename value"),strerror(errno));
		goto fail;
	}
	if(regedit_commit(&staged)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Commit failed"),strerror(errno));
		goto fail;
	}
	old=app->hive.hive;
	app->hive=staged;
	hivex_close(old);
	app->status[0]=0;
	if(renamed)app->selected_value=0;
	if(temporary)unlink(temporary);
	free(temporary);
	(void)registry_editor_reload(app);
	return true;
fail:
	saved=errno;
	if(staged.hive)hivex_close(staged.hive);
	if(temporary)unlink(temporary);
	free(temporary);
	errno=saved;
	registry_update_status(app);
	return false;
}

static bool registry_new_key_save(registry_editor_app*app){
	const char*path=lv_textarea_get_text(app->input);
	char*selected=strdup(path);
	int result;
	if(!selected)return false;
	result=regedit_mkdir(&app->hive,path);
	if(!result)result=registry_commit(app);
	if(result<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot create key"),strerror(errno));
		free(selected);
		registry_schedule(app);
		return false;
	}
	free(app->selected),app->selected=selected,selected=NULL;
	free(selected),app->child_page=0;
	registry_schedule(app);
	return true;
}

static bool registry_new_value_save(registry_editor_app*app){
	const char*name=lv_textarea_get_text(app->input);
	const char*value=lv_textarea_get_text(app->second_input);
	if(regedit_set_text(&app->hive,app->selected,name,hive_t_REG_SZ,value)<0||
		registry_commit(app)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot create value"),strerror(errno));
		registry_schedule(app);
		return false;
	}
	registry_schedule(app);
	return true;
}

static bool registry_io_save(registry_editor_app*app){
	const char*path=lv_textarea_get_text(app->input);
	registry_dialog_kind kind=app->dialog_kind;
	int result;
	if((kind==REGISTRY_DIALOG_IMPORT||kind==REGISTRY_DIALOG_EXPORT)&&
		(!lv_textarea_get_text(app->second_input)[0]||
		regedit_set_prefix(&app->hive,lv_textarea_get_text(app->second_input))<0)){
		snprintf(app->status,sizeof(app->status),"%s",_("Invalid registry prefix"));
		return false;
	}
	if(kind==REGISTRY_DIALOG_IMPORT)
		result=regedit_import(&app->hive,path,"");
	else if(kind==REGISTRY_DIALOG_EXPORT)
		result=regedit_export(&app->hive,app->selected,path);
	else result=registry_editor_open(app,path);
	if(result<0||(kind==REGISTRY_DIALOG_IMPORT&&registry_commit(app)<0)){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("File operation failed"),strerror(errno));
		registry_schedule(app);
		return false;
	}
	registry_schedule(app);
	return true;
}

static void registry_open_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	open_input_dialog(app,REGISTRY_DIALOG_OPEN,_("Open hive"),
		_("Hive file"),app->path?:"",false);
}

static void registry_import_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	open_input_dialog(app,REGISTRY_DIALOG_IMPORT,_("Import .reg"),
		_("File"),NULL,true);
}

static void registry_export_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	open_input_dialog(app,REGISTRY_DIALOG_EXPORT,_("Export .reg"),
		_("File"),NULL,true);
}

static void registry_new_key_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	open_input_dialog(app,REGISTRY_DIALOG_NEW_KEY,_("New key"),
		_("Key path"),app->selected,false);
}

static void registry_new_value_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	open_input_dialog(app,REGISTRY_DIALOG_NEW_VALUE,_("New value"),
		_("Name"),NULL,true);
}

static void registry_delete_key_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	char*root;
	if(regedit_delete_key(&app->hive,app->selected)<0)
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot delete key"),strerror(errno));
	else if(registry_commit(app)==0){
		root=regedit_key_path(&app->hive,hivex_root(app->hive.hive));
		if(root)free(app->selected),app->selected=root,app->child_page=0;
	}
	registry_schedule(app);
}

static void registry_delete_value_clicked(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	if(app->selected_value>=app->value_count||regedit_delete_value(
		&app->hive,app->selected,app->values[app->selected_value].name
	)<0)snprintf(app->status,sizeof(app->status),"%s: %s",
		_("Cannot delete value"),strerror(errno));
	else (void)registry_commit(app);
	registry_schedule(app);
}

static lv_obj_t *registry_toolbar_button(
	lv_obj_t *parent, const char *icon, const char *text, const char *accessible,
	lv_event_cb_t callback, struct registry_editor_app *app
)
{
	lv_obj_t *button = aux_m3_button(parent, AUX_M3_BUTTON_TEXT, icon, text);

	lv_obj_set_style_pad_hor(button, aux_m3_dp(10), 0);
	lv_obj_set_style_pad_ver(button, aux_m3_dp(6), 0);
	aux_lv_set_accessible_name(button, accessible);
	lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, app);
	if (!app->open)
		lv_obj_add_state(button, LV_STATE_DISABLED);
	return button;
}

static void registry_previous(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	app->child_page=app->child_page>=128?app->child_page-128:0;
	registry_schedule_lists(app);
}

static void registry_next(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	if(app->child_page+128<app->child_count)app->child_page+=128;
	registry_schedule_lists(app);
}

void registry_editor_build(lv_obj_t*screen,void*opaque){
	registry_editor_app*app=opaque;
	lv_obj_t*bar,*toolbar,*panes,*tree,*values,*status,*open;
	if(!app||!screen)return;
	app->screen=screen;
	if(app->pending){
		(void)lv_async_call_cancel(registry_render_async,app);
		app->pending=false;
	}
	if(app->lists_pending){
		(void)lv_async_call_cancel(registry_lists_async,app);
		app->lists_pending=false;
	}
	aux_m3_recycler_destroy(app->tree_recycler);
	aux_m3_recycler_destroy(app->value_recycler);
	app->tree_recycler=NULL,app->value_recycler=NULL;
	app->tree_press_holder=NULL,app->value_press_holder=NULL;
	app->value_list=NULL,app->tree=NULL,app->status_label=NULL;
	app->edit_button=NULL;
	registry_clear_refs(app);
	if(registry_load_keys(app)<0||registry_load_values(app)<0)
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot read hive"),strerror(errno));
	if(app->selected_value>=app->value_count)app->selected_value=0;
	lv_obj_clean(screen);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,_("Registry Editor"));
	open=aux_m3_app_bar_action(bar,LV_SYMBOL_DIRECTORY,_("Open"));
	lv_obj_add_event_cb(open,registry_open_clicked,LV_EVENT_CLICKED,app);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();

	lv_display_t *disp = lv_obj_get_display(screen);
	bool portrait = disp &&
		lv_display_get_horizontal_resolution(disp) <
		lv_display_get_vertical_resolution(disp);

	toolbar = lv_obj_create(screen);
	lv_obj_set_width(toolbar, LV_PCT(100));
	lv_obj_set_height(toolbar, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(toolbar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(toolbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
			      LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_bg_color(toolbar, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(toolbar, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(toolbar, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(toolbar, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(toolbar, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_pad_hor(toolbar, aux_m3_dp(8), 0);
	lv_obj_set_style_pad_ver(toolbar, aux_m3_dp(4), 0);
	lv_obj_set_style_pad_column(toolbar, aux_m3_dp(4), 0);
	lv_obj_set_scroll_dir(toolbar, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(toolbar, LV_SCROLLBAR_MODE_OFF);
	registry_toolbar_button(toolbar,LV_SYMBOL_DOWNLOAD,_("Import"),
		_("Import registry file"),registry_import_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_UPLOAD,_("Export"),
		_("Export registry file"),registry_export_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_PLUS,_("Key"),
		_("New key"),registry_new_key_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_PLUS,_("Value"),
		_("New value"),registry_new_value_clicked,app);
	app->edit_button=registry_toolbar_button(toolbar,LV_SYMBOL_EDIT,_("Edit"),
		_("Edit value"),registry_edit_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_TRASH,_("Key"),
		_("Delete key"),registry_delete_key_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_TRASH,_("Value"),
		_("Delete selected value"),registry_delete_value_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_LEFT,_("Previous keys"),
		_("Previous keys"),registry_previous,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_RIGHT,_("Next keys"),
		_("Next keys"),registry_next,app);
	registry_update_edit_action(app);
	panes = lv_obj_create(screen);
	lv_obj_set_width(panes, LV_PCT(100));
	lv_obj_set_flex_grow(panes, 1);
	lv_obj_set_flex_flow(panes, portrait && app->open ?
			     LV_FLEX_FLOW_COLUMN : LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_hor(panes, aux_m3_dp(12), 0);
	lv_obj_set_style_pad_top(panes, aux_m3_dp(12), 0);
	lv_obj_set_style_pad_bottom(panes, aux_m3_dp(8), 0);
	lv_obj_set_style_pad_gap(panes, aux_m3_dp(8), 0);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_CLICKABLE);
	tree=aux_m3_list(panes);
	if (portrait && app->open) {
		lv_obj_set_width(tree, LV_PCT(100));
		lv_obj_set_height(tree, LV_PCT(42));
		lv_obj_add_flag(tree, LV_OBJ_FLAG_SCROLLABLE);
	} else {
		lv_obj_set_width(tree, app->open ? LV_PCT(46) : LV_PCT(100));
		lv_obj_set_height(tree, app->open ? LV_PCT(100) : LV_SIZE_CONTENT);
	}
	app->tree=tree;
	if(!app->epoch)app->epoch=1;
	app->tree_recycler=aux_m3_recycler_create(tree,&(aux_m3_recycler_model){
		.count=app->key_count,.epoch=app->epoch,.revision=++app->revision,
		.min_height=aux_m3_dp(56),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=0,.layout_revision=1,
		.key_at=registry_tree_key,.find=registry_tree_find,
		.create=registry_tree_create,.bind=registry_tree_bind,
		.unbind=registry_tree_unbind,.destroy=registry_tree_destroy,.opaque=app,
	});
	if(!app->open&&!app->key_count){
		lv_obj_t*empty=aux_m3_list_item(tree,LV_SYMBOL_DIRECTORY,_("No hive open"),
			_("Tap to open a hive"));
		lv_obj_set_height(empty,LV_SIZE_CONTENT);
		lv_obj_set_style_pad_ver(empty,aux_m3_dp(12),0);
		aux_m3_list_item_chevron(empty);
		lv_obj_add_event_cb(empty,registry_open_clicked,LV_EVENT_CLICKED,app);
	}
	values=aux_m3_list(panes);
	lv_obj_set_width(values, portrait ? LV_PCT(100) : LV_SIZE_CONTENT);
	lv_obj_set_height(values, portrait ? LV_SIZE_CONTENT : LV_PCT(100));
	lv_obj_set_flex_grow(values,1);
	if(!app->open)lv_obj_add_flag(values,LV_OBJ_FLAG_HIDDEN);
	app->value_list=values;
	app->value_recycler=aux_m3_recycler_create(values,&(aux_m3_recycler_model){
		.count=app->value_count,.epoch=app->epoch,.revision=app->revision,
		.min_height=aux_m3_dp(72),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=0,.layout_revision=1,
		.key_at=registry_value_key,.find=registry_value_find,.measure=registry_value_height,
		.create=registry_value_create,.bind=registry_value_bind,
		.unbind=registry_value_unbind,.destroy=registry_value_destroy,.opaque=app,
	});
	status=aux_m3_text(screen,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(status);
	lv_obj_set_width(status, LV_PCT(100));
	lv_obj_set_style_bg_color(status, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(status, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(status, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(status, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(status, LV_BORDER_SIDE_TOP, 0);
	lv_obj_set_style_pad_hor(status, aux_m3_dp(16), 0);
	lv_obj_set_style_pad_ver(status, aux_m3_dp(10), 0);
	lv_label_set_long_mode(status, LV_LABEL_LONG_DOT);
	app->status_label=status;
	registry_update_status(app);
}
