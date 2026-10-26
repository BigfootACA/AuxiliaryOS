/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-config.h"
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static void boot_free_order(boot_config_app*app){
	free(app->order),app->order=NULL,app->order_count=0;
}

int boot_config_init(boot_config_app*app,const char*path){
	if(!app)return -(errno=EINVAL);
	memset(app,0,sizeof(*app));
	return path?boot_config_open(app,path):0;
}

int boot_config_open(boot_config_app*app,const char*path){
	bcd_store*next;
	if(!app||!path||!*path)return -(errno=EINVAL);
	if(strlen(path)>=sizeof(app->path))return -(errno=ENAMETOOLONG);
	if(!(next=bcd_store_open(path,true)))return -1;
	boot_free_order(app);
	bcd_store_close(app->store);
	app->store=next,app->selected[0]=0;
	strlcpy(app->path,path,sizeof(app->path));
	app->open=true;
	return 0;
}

void boot_config_destroy(boot_config_app*app){
	if(!app)return;
	boot_free_order(app);
	if(app->store)bcd_store_close(app->store);
	memset(app,0,sizeof(*app));
}

static int boot_reload_order(boot_config_app*app){
	bcd_object**objects;
	boot_free_order(app);
	if(!app->open)return 0;
	app->order=bcd_store_display_order(app->store);
	if(app->order){
		while(app->order[app->order_count])app->order_count++;
	}else{
		size_t count=0;
		if(!(objects=bcd_store_objects(app->store)))return -1;
		for(size_t i=0;objects[i];i++)if(bcd_object_type(objects[i])==0x10200003)count++;
		if(!(app->order=calloc(count+1,sizeof(*app->order)))){free(objects);return -1;}
		for(size_t i=0;objects[i];i++)
			if(bcd_object_type(objects[i])==0x10200003)
				app->order[app->order_count++]=objects[i];
		free(objects);
	}
	if(app->selected[0]){
		for(size_t i=0;i<app->order_count;i++)
			if(!strcmp(bcd_object_key(app->order[i]),app->selected))return 0;
	}
	app->selected[0]=0;
	if(app->order_count)strlcpy(app->selected,bcd_object_key(app->order[0]),
		sizeof(app->selected));
	return 0;
}

static size_t boot_selected_index(boot_config_app*app){
	for(size_t i=0;i<app->order_count;i++)
		if(!strcmp(bcd_object_key(app->order[i]),app->selected))return i;
	return 0;
}

static bcd_object*boot_selected(boot_config_app*app){
	size_t index=boot_selected_index(app);
	return app->order_count?app->order[index]:NULL;
}

static char*boot_element_text(bcd_object*object,uint32_t type){
	bcd_element*element=bcd_object_element_by_type(object,type);
	return element?bcd_element_string(element):NULL;
}

static void boot_device_text(bcd_object*object,char*text,size_t size){
	bcd_element*element=bcd_object_element_by_type(object,0x11000001);
	bcd_device*device=element?bcd_element_device(element):NULL;
	if(!device){
		snprintf(text,size,"%s",_("Not set"));
		return;
	}
	char*formatted=bcd_device_text(device);
	snprintf(text,size,"%s",formatted?:_("unknown"));
	free(formatted);
	bcd_device_free(device);
}

static int boot_commit(boot_config_app*app){
	if(bcd_store_commit(app->store)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Commit failed"),strerror(errno));
		return -1;
	}
	app->status[0]=0;
	return 0;
}

static void boot_render_async(void*opaque){
	boot_config_app*app=opaque;
	app->pending=false;
	if(app->screen)boot_config_build(app->screen,app);
}

static void boot_schedule(boot_config_app*app){
	if(app->pending)return;
	app->pending=true;
	lv_async_call(boot_render_async,app);
}

static void boot_select_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	lv_obj_t*item=lv_event_get_current_target(event);
	size_t index=(size_t)lv_obj_get_index(item);
	if(index>=app->order_count)return;
	strlcpy(app->selected,bcd_object_key(app->order[index]),sizeof(app->selected));
	boot_schedule(app);
}

static int boot_append_object(boot_config_app*app,bcd_object*object){
	bcd_object**next;
	if(!(next=realloc(app->order,(app->order_count+2)*sizeof(*next))))return -1;
	app->order=next,app->order[app->order_count++]=object;
	app->order[app->order_count]=NULL;
	return 0;
}

static int boot_commit_order(boot_config_app*app){
	if(bcd_store_set_display_order(app->store,app->order,app->order_count)<0)
		return -1;
	return boot_commit(app);
}

static void boot_dialog_cancel(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	if(app->dialog)aux_m3_dialog_close(app->dialog);
	app->dialog=NULL,app->input=NULL,app->edit_object=NULL;
	app->dialog_kind=BOOT_CONFIG_DIALOG_NONE;
}

static void boot_open_dialog(
	boot_config_app*app,boot_config_dialog_kind kind,
	const char*title,const char*label,const char*initial
){
	app->dialog_kind=kind;
	app->edit_object=boot_selected(app);
	app->dialog=aux_m3_dialog(app->screen,title,NULL);
	app->input=aux_m3_text_field_input(aux_m3_text_field(app->dialog,label,NULL));
	if(initial)lv_textarea_set_text(app->input,initial);
	lv_textarea_set_max_length(app->input,65535);
}

static void boot_dialog_save(lv_event_t*event);

static void boot_open_edit_dialog(
	boot_config_app*app,boot_config_dialog_kind kind,
	const char*title,const char*label,const char*initial
){
	boot_open_dialog(app,kind,title,label,initial);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Save")),
		boot_dialog_save,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Cancel")),
		boot_dialog_cancel,LV_EVENT_CLICKED,app);
}

static void boot_dialog_save(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	const char*value=lv_textarea_get_text(app->input);
	bcd_object*object=app->edit_object;
	int result=-1;
	switch(app->dialog_kind){
	case BOOT_CONFIG_DIALOG_OPEN:
		result=boot_config_open(app,value);
	break;
	case BOOT_CONFIG_DIALOG_CREATE:
		object=bcd_store_create_object(app->store,NULL,0x10200003,value);
		result=object&&boot_append_object(app,object)==0&&boot_commit_order(app)==0?0:-1;
		if(object)strlcpy(app->selected,bcd_object_key(object),sizeof(app->selected));
	break;
	case BOOT_CONFIG_DIALOG_COPY:
		object=bcd_store_copy_object(app->store,object,NULL,value);
		result=object&&boot_append_object(app,object)==0&&boot_commit_order(app)==0?0:-1;
		if(object)strlcpy(app->selected,bcd_object_key(object),sizeof(app->selected));
	break;
	case BOOT_CONFIG_DIALOG_DESCRIPTION:
		result=object?bcd_object_set_description(object,value):-1;
	break;
	case BOOT_CONFIG_DIALOG_PATH:
		if(object)result=bcd_object_set_string(object,0x12000002,value);
	break;
	case BOOT_CONFIG_DIALOG_DEVICE:
		if(object)result=bcd_object_set_device_text(object,0x11000001,value);
	break;
	case BOOT_CONFIG_DIALOG_TIMEOUT:{
		char*end;
		unsigned long timeout;
		errno=0,timeout=strtoul(value,&end,10);
		if(!errno&&end!=value&&!*end&&timeout<=UINT32_MAX)
			result=bcd_store_set_timeout(app->store,(uint32_t)timeout);
		else errno=EINVAL;
	}break;
	default:result=-(errno=EINVAL);
	}
	if(result==0&&app->dialog_kind!=BOOT_CONFIG_DIALOG_CREATE&&
		app->dialog_kind!=BOOT_CONFIG_DIALOG_COPY&&
		app->dialog_kind!=BOOT_CONFIG_DIALOG_OPEN)result=boot_commit(app);
	if(result<0)snprintf(app->status,sizeof(app->status),"%s: %s",
		_("Cannot save boot setting"),strerror(errno));
	aux_m3_dialog_close(app->dialog);
	app->dialog=NULL,app->input=NULL,app->edit_object=NULL;
	app->dialog_kind=BOOT_CONFIG_DIALOG_NONE;
	boot_schedule(app);
}

static void boot_add_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_CREATE,_("New boot entry"),
		_("Description"),_("New boot entry"));
}

static void boot_open_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_OPEN,_("Open BCD store"),
		_("Store file"),app->path);
}

static void boot_copy_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	char*description=boot_selected(app)?bcd_object_description(boot_selected(app)):NULL;
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_COPY,_("Copy boot entry"),
		_("Description"),description);
	free(description);
}

static void boot_delete_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	if(!object)return;
	if(bcd_store_delete_object(app->store,object)<0||
		boot_commit(app)<0)
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot delete entry"),strerror(errno));
	app->selected[0]=0;
	(void)boot_reload_order(app);
	boot_schedule(app);
}

static void boot_default_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	if(!object||bcd_store_set_default(app->store,object)<0||boot_commit(app)<0)
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot set default entry"),strerror(errno));
	boot_schedule(app);
}

static void boot_move(boot_config_app*app,bool up){
	size_t index=boot_selected_index(app);
	bcd_object*swap;
	if(!app->order_count||(up&&!index)||(!up&&index+1>=app->order_count))return;
	swap=app->order[up?index-1:index+1];
	app->order[up?index-1:index+1]=app->order[index],app->order[index]=swap;
	if(boot_commit_order(app)<0)snprintf(app->status,sizeof(app->status),
		"%s: %s",_("Cannot change display order"),strerror(errno));
	boot_schedule(app);
}

static void boot_move_up_clicked(lv_event_t*event){
	boot_move(lv_event_get_user_data(event),true);
}

static void boot_move_down_clicked(lv_event_t*event){
	boot_move(lv_event_get_user_data(event),false);
}

static void boot_edit_description_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	char*description=boot_selected(app)?bcd_object_description(boot_selected(app)):NULL;
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_DESCRIPTION,
		_("Edit description"),_("Description"),description);
	free(description);
}

static void boot_edit_path_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	char*path=boot_selected(app)?boot_element_text(boot_selected(app),0x12000002):NULL;
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_PATH,_("Edit path"),
		_("Windows path"),path);
	free(path);
}

static void boot_edit_device_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	bcd_element*element=object?bcd_object_element_by_type(object,0x11000001):NULL;
	bcd_device*device=element?bcd_element_device(element):NULL;
	char*text=device?bcd_device_text(device):strdup("");
	bcd_device_free(device);
	if(!text||strlen(text)>65535){
		free(text);
		snprintf(app->status,sizeof(app->status),"%s",_("Cannot edit this device"));
		boot_schedule(app);
		return;
	}
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_DEVICE,_("Edit device"),
		_("Device"),text);
	free(text);
}

static void boot_timeout_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	char text[32];
	uint32_t timeout=0;
	(void)bcd_store_timeout(app->store,&timeout);
	snprintf(text,sizeof(text),"%u",timeout);
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_TIMEOUT,_("Boot timeout"),
		_("Seconds"),text);
}

static lv_obj_t*boot_toolbar_button(
	lv_obj_t*parent,const char*icon,const char*text,const char*accessible,
	lv_event_cb_t callback,void*opaque
){
	lv_obj_t*button=aux_m3_button(parent,AUX_M3_BUTTON_TEXT,icon,text);
	aux_lv_set_accessible_name(button,accessible);
	if(callback)lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,opaque);
	return button;
}

void boot_config_build(lv_obj_t*screen,void*opaque){
	boot_config_app*app=opaque;
	bcd_object*selected;
	char value[BOOT_CONFIG_TEXT_MAX];
	char*text;
	lv_obj_t*bar,*toolbar,*panes,*list,*detail,*item,*up,*down;
	if(!app||!screen)return;
	app->screen=screen;
	if(boot_reload_order(app)<0)snprintf(app->status,sizeof(app->status),
		"%s: %s",_("Cannot read boot entries"),strerror(errno));
	lv_obj_clean(screen);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,_("Boot Configuration"));
	item=aux_m3_app_bar_action(bar,LV_SYMBOL_DIRECTORY,_("Open"));
	lv_obj_add_event_cb(item,boot_open_clicked,LV_EVENT_CLICKED,app);
	toolbar=lv_obj_create(screen);
	lv_obj_set_width(toolbar,LV_PCT(100));
	lv_obj_set_height(toolbar,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(toolbar,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_all(toolbar,aux_m3_dp(4),0);
	lv_obj_remove_flag(toolbar,LV_OBJ_FLAG_SCROLLABLE);
	boot_toolbar_button(toolbar,LV_SYMBOL_PLUS,_("Add"),_("New boot entry"),
		boot_add_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_COPY,_("Copy"),_("Copy boot entry"),
		boot_copy_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_TRASH,_("Delete"),_("Delete boot entry"),
		boot_delete_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_OK,_("Default"),_("Set default boot entry"),
		boot_default_clicked,app);
	up=boot_toolbar_button(toolbar,LV_SYMBOL_UP,_("Up"),_("Move entry up"),NULL,NULL);
	lv_obj_add_event_cb(up,boot_move_up_clicked,LV_EVENT_CLICKED,app);
	down=boot_toolbar_button(toolbar,LV_SYMBOL_DOWN,_("Down"),_("Move entry down"),NULL,NULL);
	lv_obj_add_event_cb(down,boot_move_down_clicked,LV_EVENT_CLICKED,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_SETTINGS,_("Timeout"),_("Edit boot timeout"),
		boot_timeout_clicked,app);
	if(!app->open)for(uint32_t index=0;index<lv_obj_get_child_count(toolbar);index++)
		lv_obj_add_state(lv_obj_get_child(toolbar,(int32_t)index),LV_STATE_DISABLED);
	panes=lv_obj_create(screen);
	lv_obj_set_width(panes,LV_PCT(100));
	lv_obj_set_flex_grow(panes,1);
	lv_obj_set_flex_flow(panes,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_gap(panes,aux_m3_dp(8),0);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(panes,LV_OBJ_FLAG_CLICKABLE);
	list=aux_m3_list(panes);
	lv_obj_set_width(list,LV_PCT(45));
	lv_obj_set_height(list,LV_PCT(100));
	app->list=list;
	for(size_t i=0;i<app->order_count;i++){
		char*description=bcd_object_description(app->order[i]);
		item=aux_m3_list_item(list,LV_SYMBOL_POWER,
			description?description:bcd_object_key(app->order[i]),
			bcd_object_key(app->order[i]));
		free(description);
		if(!strcmp(bcd_object_key(app->order[i]),app->selected))
			aux_m3_list_item_set_selected(item,true);
		lv_obj_add_event_cb(item,boot_select_clicked,LV_EVENT_CLICKED,app);
	}
	detail=aux_m3_list(panes);
	lv_obj_set_height(detail,LV_PCT(100));
	lv_obj_set_flex_grow(detail,1);
	app->detail=detail;
	selected=boot_selected(app);
	if(selected){
		boot_device_text(selected,value,sizeof(value));
		aux_m3_list_item(detail,LV_SYMBOL_DRIVE,_("Device"),value);
		text=boot_element_text(selected,0x12000002);
		aux_m3_list_item(detail,LV_SYMBOL_FILE,_("Path"),text?text:_("Not set"));
		free(text);
		snprintf(value,sizeof(value),"%s",bcd_object_type_name(selected)?:
			_("Unknown entry"));
		aux_m3_list_item(detail,LV_SYMBOL_LIST,_("Type"),value);
		{
			uint32_t timeout=0;
			(void)bcd_store_timeout(app->store,&timeout);
			snprintf(value,sizeof(value),"%u",timeout);
			aux_m3_list_item(detail,LV_SYMBOL_SETTINGS,_("Timeout"),value);
		}
		item=aux_m3_list_item(detail,LV_SYMBOL_EDIT,_("Description"),
			(text=bcd_object_description(selected))?text:_("Not set"));
		free(text);
		lv_obj_add_event_cb(item,boot_edit_description_clicked,LV_EVENT_CLICKED,app);
		item=aux_m3_list_item(detail,LV_SYMBOL_FILE,_("Path"),NULL);
		aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,boot_edit_path_clicked,LV_EVENT_CLICKED,app);
		item=aux_m3_list_item(detail,LV_SYMBOL_DRIVE,_("Device"),NULL);
		aux_m3_list_item_chevron(item);
		lv_obj_add_event_cb(item,boot_edit_device_clicked,LV_EVENT_CLICKED,app);
	}
	item=aux_m3_text(screen,AUX_M3_TEXT_BODY_SMALL,
		app->status[0]?app->status:app->selected);
	aux_m3_text_set_variant(item);
	lv_label_set_long_mode(item,LV_LABEL_LONG_DOT);
}
