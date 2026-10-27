/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"registry-editor.h"
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static void registry_render_async(void*opaque);
static void registry_lists_async(void*opaque);

static void registry_clear_refs(registry_editor_app*app){
	for(size_t i=0;i<app->key_count;i++)free(app->keys[i].path),free(app->keys[i].name);
	free(app->keys),app->keys=NULL,app->key_count=0;
	for(size_t i=0;i<app->value_count;i++)free(app->values[i].name);
	free(app->values),app->values=NULL,app->value_count=0;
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
	if(app->open)regedit_close(&app->hive);
	registry_clear_refs(app);
	free(app->selected),free(app->path);
	app->hive=next,app->selected=selected,app->path=copy;
	app->open=true,app->status[0]=0,app->child_page=0;
	return 0;
}

int registry_editor_init(registry_editor_app*app,const char*path){
	if(!app)return -(errno=EINVAL);
	memset(app,0,sizeof(*app));
	return path?registry_editor_open(app,path):0;
}

void registry_editor_destroy(registry_editor_app*app){
	if(!app)return;
	if(app->dialog)aux_lv_dialog_close(app->dialog);
	if(app->pending)(void)lv_async_call_cancel(registry_render_async,app);
	if(app->lists_pending)(void)lv_async_call_cancel(registry_lists_async,app);
	aux_m3_vlist_destroy(app->value_vlist);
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

static char*registry_value_edit_text(hive_h*hive,hive_node_h node,const char*name){
	hive_value_h value=hivex_node_get_value(hive,node,name?name:"");
	hive_type type;
	size_t length=0;
	char*data,*text;
	if(!value||hivex_value_type(hive,value,&type,&length)<0)return NULL;
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		return hivex_value_string(hive,value);
	case hive_t_REG_MULTI_SZ:{
		if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
		text=regedit_multi_text(data,length);
		free(data);
		return text;
	}
	case hive_t_REG_DWORD:
		if(asprintf(&text,"0x%08x",(uint32_t)hivex_value_dword(hive,value))<0)
			return NULL;
		return text;
	case hive_t_REG_QWORD:
		if(asprintf(&text,"0x%016llx",
			(unsigned long long)hivex_value_qword(hive,value))<0)return NULL;
		return text;
	default:
		if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
		if(!(text=malloc(length*3+1))){free(data);return NULL;}
		text[0]=0;
		for(size_t i=0;i<length;i++)sprintf(text+strlen(text),"%s%02x",
			i?" ":"",(uint8_t)data[i]);
		free(data);
		return text;
	}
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
	}
	free(values);
	return 0;
}

static void registry_render_async(void*opaque){
	registry_editor_app*app=opaque;
	app->pending=false;
	if(app->screen)registry_editor_build(app->screen,app);
}

static void registry_lists_async(void*opaque){
	registry_editor_app*app=opaque;
	app->lists_pending=false;
	if(app->screen)(void)registry_editor_reload(app);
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
	size_t index=(size_t)(uintptr_t)lv_obj_get_user_data(item);
	if(!index||index>app->key_count)return;
	index--;
	char*path=strdup(app->keys[index].path);
	if(!path)return;
	free(app->selected),app->selected=path,app->child_page=0;
	app->selected_value=0;
	if(app->selected_row&&app->selected_row!=item)
		aux_m3_list_item_set_selected(app->selected_row,false);
	app->selected_row=item;
	aux_m3_list_item_set_selected(item,true);
	registry_schedule_lists(app);
}

static void registry_select_value(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index=(size_t)(uintptr_t)lv_obj_get_user_data(item);
	if(index&&index<=app->value_count)app->selected_value=index-1;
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

static int32_t registry_value_height(size_t index,void*opaque){
	(void)index,(void)opaque;
	return aux_m3_dp(72);
}

static lv_obj_t*registry_value_row(lv_obj_t*parent,size_t index,void*opaque){
	registry_editor_app*app=opaque;
	char supporting[REGISTRY_NAME_MAX+220];
	lv_obj_t*item;
	if(index>=app->value_count)return NULL;
	if(!app->values[index].summary_loaded){
		registry_value_summary(app->hive.hive,app->values[index].value,
			app->values[index].type,app->values[index].summary,
			sizeof(app->values[index].summary));
		app->values[index].summary_loaded=true;
	}
	snprintf(supporting,sizeof(supporting),"%s  %s",
		regedit_type_name(app->values[index].type),app->values[index].summary);
	item=aux_m3_list_item(parent,NULL,
		app->values[index].name[0]?app->values[index].name:"(Default)",supporting);
	lv_obj_set_user_data(item,(void*)(uintptr_t)(index+1));
	aux_m3_list_item_chevron(item);
	aux_lv_set_accessible_name(item,supporting);
	lv_obj_add_event_cb(item,registry_select_value,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(item,registry_edit_value,LV_EVENT_CLICKED,app);
	return item;
}

static void registry_update_status(registry_editor_app*app){
	if(!app->status_label)return;
	lv_label_set_text(app->status_label,
		app->status[0]?app->status:(app->selected?app->selected:_("Open a hive to begin")));
}

static void registry_render_tree(registry_editor_app*app){
	if(!app->tree)return;
	lv_obj_clean(app->tree);
	app->selected_row=NULL;
	for(size_t i=0;i<app->key_count;i++){
		lv_obj_t*item;
		size_t depth=app->keys[i].depth>8?8:app->keys[i].depth;
		item=aux_m3_list_item(app->tree,depth?LV_SYMBOL_DIRECTORY:LV_SYMBOL_HOME,
			app->keys[i].name[0]?app->keys[i].name:"/",app->keys[i].path);
		lv_obj_set_user_data(item,(void*)(uintptr_t)(i+1));
		if(!strcmp(app->keys[i].path,app->selected)){
			aux_m3_list_item_set_selected(item,true);
			app->selected_row=item;
		}
		lv_obj_add_event_cb(item,registry_select_key,LV_EVENT_CLICKED,app);
	}
}

int registry_editor_reload(registry_editor_app*app){
	registry_editor_app staged;
	int error;
	if(!app)return -(errno=EINVAL);
	staged=*app;
	staged.keys=NULL,staged.key_count=0,staged.child_count=0;
	staged.values=NULL,staged.value_count=0;
	staged.selected_row=NULL;
	if(registry_load_keys(&staged)<0||registry_load_values(&staged)<0){
		error=errno;
		registry_clear_refs(&staged);
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot read hive"),strerror(error));
		registry_update_status(app);
		return -1;
	}
	(void)aux_m3_vlist_set_count(app->value_vlist,0);
	lv_obj_clean(app->tree);
	app->selected_row=NULL;
	registry_clear_refs(app);
	app->keys=staged.keys,app->key_count=staged.key_count;
	app->child_count=staged.child_count,app->child_page=staged.child_page;
	app->values=staged.values,app->value_count=staged.value_count;
	if(app->selected_value>=app->value_count)app->selected_value=0;
	registry_render_tree(app);
	if(app->value_vlist&&aux_m3_vlist_set_count(app->value_vlist,app->value_count)<0)
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot show values"),strerror(errno));
	registry_update_status(app);
	return 0;
}

static void registry_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	registry_editor_app*app=opaque;
	(void)text,(void)response;
	app->dialog=NULL,app->input=app->second_input=NULL;
	free(app->edit_name),app->edit_name=NULL;
	app->dialog_kind=REGISTRY_DIALOG_NONE;
}

static bool registry_dialog_submit(void*opaque){
	registry_editor_app*app=opaque;
	if(app->dialog_kind==REGISTRY_DIALOG_NEW_KEY)return registry_new_key_save(app);
	if(app->dialog_kind==REGISTRY_DIALOG_NEW_VALUE)return registry_new_value_save(app);
	if(app->dialog_kind==REGISTRY_DIALOG_EDIT_VALUE)return registry_edit_save(app);
	return registry_io_save(app);
}

static void registry_dialog_ready(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	(void)aux_lv_dialog_complete(app->dialog,AUX_LV_DIALOG_ACCEPT);
}

static void open_input_dialog(
	registry_editor_app*app,registry_dialog_kind kind,
	const char*title,const char*label,const char*initial,bool second
){
	registry_dialog_build build={app,label,initial,second,kind};
	app->dialog_kind=kind;
	app->dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(app->screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=title,
			.cancel_label=_("Cancel"),
			.accept_label=_("Save"),.submit=registry_dialog_submit,
			.build=registry_dialog_build_content,.build_opaque=&build,
		},registry_dialog_done,app
	);
	if(!app->dialog)return;
	if(kind==REGISTRY_DIALOG_EDIT_VALUE&&app->edit_type==hive_t_REG_MULTI_SZ)
		lv_textarea_set_one_line(app->input,false);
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

static void registry_edit_value(lv_event_t*event){
	registry_editor_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index=(size_t)(uintptr_t)lv_obj_get_user_data(item);
	hive_node_h node;
	char*text;
	if(!index||index>app->value_count)return;
	index--;
	node=regedit_node(&app->hive,app->selected,false);
	if(!node)return;
	app->selected_value=index;
	free(app->edit_name),app->edit_name=strdup(app->values[index].name);
	if(!app->edit_name)return;
	app->edit_type=app->values[index].type;
	text=registry_value_edit_text(app->hive.hive,node,app->edit_name);
	if(!text||strlen(text)>65535){
		if(text)free(text),errno=E2BIG;
		snprintf(app->status,sizeof(app->status),"%s: %s",_("Invalid value"),strerror(errno));
		free(app->edit_name),app->edit_name=NULL;
		registry_schedule(app);
		return;
	}
	open_input_dialog(app,REGISTRY_DIALOG_EDIT_VALUE,_("Edit value"),
		app->edit_type==hive_t_REG_MULTI_SZ?_("Quoted strings, one per line"):
		regedit_type_name(app->edit_type),text,false);
	free(text);
}

static bool registry_edit_save(registry_editor_app*app){
	const char*text=lv_textarea_get_text(app->input);
	if(regedit_set_text(&app->hive,app->selected,app->edit_name,
		app->edit_type,text)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Invalid value"),strerror(errno));
		registry_schedule(app);
		return false;
	}else if(registry_commit(app)<0){
		registry_schedule(app);
		return false;
	}
	registry_schedule(app);
	return true;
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

static lv_obj_t*registry_toolbar_button(
	lv_obj_t*parent,const char*icon,const char*text,const char*accessible,
	lv_event_cb_t callback,registry_editor_app*app
){
	lv_obj_t*button=aux_m3_button(parent,AUX_M3_BUTTON_TEXT,icon,text);
	aux_lv_set_accessible_name(button,accessible);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,app);
	if(!app->open)lv_obj_add_state(button,LV_STATE_DISABLED);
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
	aux_m3_vlist_destroy(app->value_vlist);
	app->value_vlist=NULL,app->value_list=NULL,app->tree=NULL;
	app->selected_row=NULL,app->status_label=NULL;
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
	toolbar=lv_obj_create(screen);
	lv_obj_set_width(toolbar,LV_PCT(100));
	lv_obj_set_height(toolbar,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(toolbar,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_all(toolbar,aux_m3_dp(4),0);
	lv_obj_remove_flag(toolbar,LV_OBJ_FLAG_SCROLLABLE);
	registry_toolbar_button(toolbar,LV_SYMBOL_DOWNLOAD,_("Import"),
		_("Import registry file"),registry_import_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_UPLOAD,_("Export"),
		_("Export registry file"),registry_export_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_PLUS,_("Key"),
		_("New key"),registry_new_key_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_PLUS,_("Value"),
		_("New value"),registry_new_value_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_TRASH,_("Key"),
		_("Delete key"),registry_delete_key_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_TRASH,_("Value"),
		_("Delete selected value"),registry_delete_value_clicked,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_LEFT,_("Previous keys"),
		_("Previous keys"),registry_previous,app);
	registry_toolbar_button(toolbar,LV_SYMBOL_RIGHT,_("Next keys"),
		_("Next keys"),registry_next,app);
	panes=lv_obj_create(screen);
	lv_obj_set_width(panes,LV_PCT(100));
	lv_obj_set_flex_grow(panes,1);
	lv_obj_set_flex_flow(panes,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_gap(panes,aux_m3_dp(8),0);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_CLICKABLE);
	tree=aux_m3_list(panes);
	lv_obj_set_width(tree,LV_PCT(46));
	lv_obj_set_height(tree,LV_PCT(100));
	app->tree=tree;
	registry_render_tree(app);
	values=aux_m3_list(panes);
	lv_obj_set_height(values,LV_PCT(100));
	lv_obj_set_flex_grow(values,1);
	app->value_list=values;
	app->value_vlist=aux_m3_vlist_create(
		values,app->value_count,registry_value_height,registry_value_row,app);
	status=aux_m3_text(screen,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(status);
	lv_label_set_long_mode(status,LV_LABEL_LONG_DOT);
	app->status_label=status;
	registry_update_status(app);
}
