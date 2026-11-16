/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-config.h"
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<ctype.h>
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
	free(app->app_items);
	app->app_items=NULL,app->app_item_count=0,app->app_item=NULL;
	bcd_store_close(app->store);
	app->store=next,app->selected[0]=0;
	strlcpy(app->path,path,sizeof(app->path));
	app->open=true;
	return 0;
}

void boot_config_destroy(boot_config_app*app){
	if(!app)return;
	boot_free_order(app);
	free(app->app_items);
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
	free(app->app_items);
	app->app_items=NULL,app->app_item_count=0,app->app_item=NULL;
	app->dialog=NULL,app->input=NULL,app->dialog_error=NULL,app->edit_object=NULL;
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
	lv_textarea_set_max_length(app->input,
		kind==BOOT_CONFIG_DIALOG_LOCALE?BCD_LOCALE_MAX_LENGTH:65535);
	if(initial)lv_textarea_set_text(app->input,initial);
	if(kind==BOOT_CONFIG_DIALOG_LOCALE){
		app->dialog_error=aux_m3_text(app->dialog,AUX_M3_TEXT_BODY_SMALL,"");
		lv_obj_set_style_text_color(app->dialog_error,
			aux_m3_scheme_current()->error,0);
	}
}

static void boot_dialog_save(lv_event_t*event);

static lv_obj_t*boot_dialog_input_on(
	lv_obj_t*parent,const char*label,const char*placeholder,const char*initial
){
	lv_obj_t*field=aux_m3_text_field(parent,label,placeholder);
	lv_obj_t*input=aux_m3_text_field_input(field);
	if(initial)lv_textarea_set_text(input,initial);
	return input;
}

static lv_obj_t*boot_dialog_input(
	boot_config_app*app,const char*label,const char*placeholder,const char*initial
){
	return boot_dialog_input_on(app->dialog,label,placeholder,initial);
}

static lv_obj_t*boot_dialog_check_on(
	lv_obj_t*parent,const char*label,bool checked
){
	lv_obj_t*check=lv_checkbox_create(parent);
	lv_checkbox_set_text(check,label);
	aux_lv_set_accessible_name(check,label);
	if(checked)lv_obj_add_state(check,LV_STATE_CHECKED);
	else lv_obj_remove_state(check,LV_STATE_CHECKED);
	return check;
}

static lv_obj_t*boot_dialog_check(
	boot_config_app*app,const char*label,bool checked
){
	return boot_dialog_check_on(app->dialog,label,checked);
}

static lv_obj_t*boot_dialog_dropdown_on(
	lv_obj_t*parent,const char*label,
	const char*const*options,size_t count,size_t selected
){
	lv_obj_t*text=aux_m3_text(parent,AUX_M3_TEXT_BODY_SMALL,label);
	lv_obj_t*dropdown=lv_dropdown_create(parent);
	aux_m3_text_set_variant(text);
	lv_dropdown_clear_options(dropdown);
	for(size_t index=0;index<count;index++)
		lv_dropdown_add_option(dropdown,_(options[index]),(uint32_t)index);
	lv_dropdown_set_selected(dropdown,(uint32_t)selected);
	lv_obj_set_width(dropdown,LV_PCT(100));
	aux_lv_set_accessible_name(dropdown,label);
	return dropdown;
}

static lv_obj_t*boot_dialog_dropdown(
	boot_config_app*app,const char*label,
	const char*const*options,size_t count,size_t selected
){
	return boot_dialog_dropdown_on(app->dialog,label,options,count,selected);
}

static lv_obj_t*boot_dialog_tabs(boot_config_app*app){
	lv_obj_t*tabs=lv_tabview_create(lv_msgbox_get_content(app->dialog));
	lv_tabview_set_tab_bar_size(tabs,aux_m3_dp(40));
	lv_obj_set_width(tabs,LV_PCT(100));
	lv_obj_set_height(tabs,aux_m3_dp(240));
	return tabs;
}

static lv_obj_t*boot_dialog_tab(lv_obj_t*tabs,const char*name){
	lv_obj_t*page=lv_tabview_add_tab(tabs,_(name));
	lv_obj_set_flex_flow(page,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(page,aux_m3_dp(8),0);
	lv_obj_set_style_pad_row(page,aux_m3_dp(6),0);
	lv_obj_set_scroll_dir(page,LV_DIR_VER);
	return page;
}

static char*boot_object_text(bcd_object*object,uint32_t type){
	bcd_element*element=object?bcd_object_element_by_type(object,type):NULL;
	return element?bcd_element_string(element):NULL;
}

static char*boot_object_guid_list(bcd_object*object,uint32_t type){
	bcd_element*element=object?bcd_object_element_by_type(object,type):NULL;
	return element?bcd_element_guid_list_text(element):NULL;
}

static void boot_load_number(
	bcd_object*object,uint32_t type,lv_obj_t*input
){
	bcd_element*element=object?bcd_object_element_by_type(object,type):NULL;
	char text[32]="";
	if(element)snprintf(text,sizeof(text),"%llu",
		(unsigned long long)bcd_element_number(element,0));
	lv_textarea_set_text(input,text);
}

static bool boot_parse_number(const char*text,uint64_t*value){
	char*end;
	unsigned long long number;
	if(!text||!*text||!value)return false;
	errno=0,number=strtoull(text,&end,0);
	if(errno||end==text||*end)return false;
	*value=number;
	return true;
}

static int boot_object_set_number(
	bcd_object*object,uint32_t type,const char*text
){
	bcd_element*element;
	uint64_t value;
	if(!boot_parse_number(text,&value))return -(errno=EINVAL);
	if(!(element=bcd_object_element_by_type(object,type))&&
		!(element=bcd_object_create_element(object,type)))return -1;
	return bcd_element_set_number(element,value);
}

static void boot_dialog_done(boot_config_app*app){
	if(app->dialog)aux_m3_dialog_close(app->dialog);
	free(app->app_items);
	app->app_items=NULL,app->app_item_count=0,app->app_item=NULL;
	app->dialog=NULL,app->input=NULL,app->dialog_error=NULL,app->edit_object=NULL;
	app->dialog_kind=BOOT_CONFIG_DIALOG_NONE;
	boot_schedule(app);
}

static void boot_dialog_fail(
	boot_config_app*app,const char*message,int error
){
	char path[BOOT_CONFIG_PATH_MAX],selected[sizeof(app->selected)];
	strlcpy(path,app->path,sizeof(path));
	strlcpy(selected,app->selected,sizeof(selected));
	snprintf(app->status,sizeof(app->status),"%s: %s",
		message,strerror(error?:EIO));
	if(app->dialog_kind!=BOOT_CONFIG_DIALOG_OPEN&&path[0]){
		if(boot_config_open(app,path)<0){
			snprintf(app->status,sizeof(app->status),"%s: %s",
				_("Cannot restore BCD store"),strerror(errno));
			boot_free_order(app);
			free(app->app_items);
			app->app_items=NULL,app->app_item_count=0,app->app_item=NULL;
			if(app->store)bcd_store_close(app->store);
			app->store=NULL,app->open=false,app->selected[0]=0;
		}else strlcpy(app->selected,selected,sizeof(app->selected));
	}
	boot_dialog_done(app);
}

static void boot_app_item_load(boot_config_app*app){
	bcd_object*object;
	char*text;
	uint32_t selected=lv_dropdown_get_selected(app->app_item_select);
	if(selected>=app->app_item_count)return;
	object=app->app_items[selected];
	app->app_item=object;
	if((text=bcd_object_description(object)))
		lv_textarea_set_text(app->app_item_title,text);
	else lv_textarea_set_text(app->app_item_title,"");
	free(text);
	text=boot_object_text(object,0x12000002);
	lv_textarea_set_text(app->app_item_path,text?text:"");
	free(text);
	text=boot_object_text(object,0x22000002);
	lv_textarea_set_text(app->app_item_root,text?text:"");
	free(text);
	text=boot_object_text(object,0x12000005);
	lv_textarea_set_text(app->app_item_language,text?text:"");
	free(text);
	text=boot_object_guid_list(object,0x14000006);
	lv_textarea_set_text(app->app_item_inherited,text?text:"");
	free(text);
	boot_load_number(object,0x25000001,app->app_item_pass_count);
	boot_load_number(object,0x25000003,app->app_item_failure_count);
	if(bcd_object_boolean(object,0x26000003,false))
		lv_obj_add_state(app->app_item_resume_custom,LV_STATE_CHECKED);
	else lv_obj_remove_state(app->app_item_resume_custom,LV_STATE_CHECKED);
	if(bcd_object_boolean(object,0x26000006,false))
		lv_obj_add_state(app->app_item_resume_debug,LV_STATE_CHECKED);
	else lv_obj_remove_state(app->app_item_resume_debug,LV_STATE_CHECKED);
}

static void boot_app_item_changed(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	boot_app_item_load(app);
}

static void boot_app_item_save(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=app->app_item;
	const char*title=lv_textarea_get_text(app->app_item_title);
	const char*path=lv_textarea_get_text(app->app_item_path);
	const char*root=lv_textarea_get_text(app->app_item_root);
	const char*locale=lv_textarea_get_text(app->app_item_language);
	const char*inherited=lv_textarea_get_text(app->app_item_inherited);
	const char*pass=lv_textarea_get_text(app->app_item_pass_count);
	const char*failure=lv_textarea_get_text(app->app_item_failure_count);
	uint32_t type=bcd_object_type(object);
	int result=-1;
	if(!object||type==0){errno=EINVAL;goto done;}
	if(*locale&&bcd_locale_validate(locale,strlen(locale))<0){
		if(app->dialog_error)lv_label_set_text(app->dialog_error,
			_("Invalid language tag"));
		return;
	}
	if(bcd_object_set_description(object,title)<0)goto done;
	if(*locale){
		if(bcd_object_set_string(object,0x12000005,locale)<0)goto done;
	}else{
		bcd_element*element=bcd_object_element_by_type(object,0x12000005);
		if(element&&bcd_object_delete_element(object,element)<0)goto done;
	}
	if(bcd_object_set_guid_list_text(object,0x14000006,inherited)<0)goto done;
	if(type==0x10200003||type==0x20200003||type==0x1020000a){
		if(path[0]&&bcd_object_set_string(object,0x12000002,path)<0)goto done;
		if(root[0]&&bcd_object_set_string(object,0x22000002,root)<0)goto done;
	}
	if(type==0x10200005||type==0x20200005){
		if(pass[0]&&boot_object_set_number(object,0x25000001,pass)<0)goto invalid;
		if(failure[0]&&boot_object_set_number(object,0x25000003,failure)<0)goto invalid;
	}
	if(type==0x10200004||type==0x20200004){
		if(bcd_object_set_boolean(object,0x26000003,
			lv_obj_has_state(app->app_item_resume_custom,LV_STATE_CHECKED))<0||
			bcd_object_set_boolean(object,0x26000006,
			lv_obj_has_state(app->app_item_resume_debug,LV_STATE_CHECKED))<0)goto done;
	}
	result=boot_commit(app);
	goto done;
	invalid:
	errno=EINVAL;
	done:
	if(result<0){
		boot_dialog_fail(app,_("Cannot save application item"),errno);
		return;
	}
	boot_dialog_done(app);
}

static void boot_app_items_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	char label[BOOT_CONFIG_TEXT_MAX];
	free(app->app_items);
	app->app_items=bcd_store_app_items(app->store);
	app->app_item_count=0;
	if(app->app_items)while(app->app_items[app->app_item_count])app->app_item_count++;
	if(!app->app_item_count){
		free(app->app_items);
		app->app_items=NULL;
		snprintf(app->status,sizeof(app->status),"%s",_("No application items"));
		boot_schedule(app);
		return;
	}
	app->dialog_kind=BOOT_CONFIG_DIALOG_APP_ITEM;
	app->edit_object=NULL,app->input=NULL,app->app_item=NULL;
	app->dialog=aux_m3_dialog(app->screen,_("Application item"),NULL);
	lv_obj_set_scroll_dir(lv_msgbox_get_content(app->dialog),LV_DIR_VER);
	app->app_item_select=boot_dialog_dropdown(app,_("Item"),NULL,0,0);
	lv_dropdown_clear_options(app->app_item_select);
	for(size_t index=0;index<app->app_item_count;index++){
		char*description=bcd_object_description(app->app_items[index]);
		snprintf(label,sizeof(label),"%s (%s)",
			description?description:bcd_object_key(app->app_items[index]),
			bcd_object_type_name(app->app_items[index])?:
			_("Unknown item"));
		lv_dropdown_add_option(app->app_item_select,label,(uint32_t)index);
		free(description);
	}
	lv_dropdown_set_selected(app->app_item_select,0);
	lv_obj_add_event_cb(app->app_item_select,boot_app_item_changed,
		LV_EVENT_VALUE_CHANGED,app);
	app->app_item_title=boot_dialog_input(app,_("Title"),NULL,NULL);
	app->app_item_path=boot_dialog_input(app,_("Application path"),
		"\\Windows\\system32\\winload.efi",NULL);
	app->app_item_root=boot_dialog_input(app,_("System root"),"\\Windows",NULL);
	app->app_item_language=boot_dialog_input(app,_("Language"),"en-US",NULL);
	lv_textarea_set_max_length(app->app_item_language,BCD_LOCALE_MAX_LENGTH);
	app->app_item_inherited=boot_dialog_input(app,_("Inherited objects"),NULL,NULL);
	lv_textarea_set_one_line(app->app_item_inherited,false);
	lv_obj_set_height(app->app_item_inherited,aux_m3_dp(80));
	app->app_item_pass_count=boot_dialog_input(app,_("Pass count"),"1",NULL);
	app->app_item_failure_count=boot_dialog_input(app,_("Failure count"),"0",NULL);
	app->app_item_resume_custom=boot_dialog_check(app,_("Use custom resume settings"),false);
	app->app_item_resume_debug=boot_dialog_check(app,_("Resume debug option"),false);
	app->dialog_error=aux_m3_text(app->dialog,AUX_M3_TEXT_BODY_SMALL,"");
	lv_obj_set_style_text_color(app->dialog_error,
		aux_m3_scheme_current()->error,0);
	boot_app_item_load(app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Save")),
		boot_app_item_save,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Cancel")),
		boot_dialog_cancel,LV_EVENT_CLICKED,app);
}

static int boot_info_reference(
	boot_config_app*app,const char*text,bool*present,bcd_guid*guid
){
	bcd_object*object;
	char value[BOOT_CONFIG_TEXT_MAX];
	size_t length;
	if(!text||!present||!guid)return -(errno=EINVAL);
	strlcpy(value,text,sizeof(value));
	length=strlen(value);
	while(length&&isspace((unsigned char)value[length-1]))value[--length]=0;
	if(!value[0]){
		*present=false;
		return 0;
	}
	if(!(object=bcd_store_object(app->store,value)))return -1;
	*present=true,*guid=*bcd_object_guid(object);
	return 0;
}

static void boot_info_fail(
	boot_config_app*app,const char*message
){
	if(app->dialog_error)lv_label_set_text(app->dialog_error,_(message));
	else snprintf(app->status,sizeof(app->status),"%s",_(message));
}

static void boot_info_save(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	const char*description=lv_textarea_get_text(app->info_description);
	const char*locale=lv_textarea_get_text(app->info_language);
	const char*timeout=lv_textarea_get_text(app->info_timeout);
	const char*default_text=lv_textarea_get_text(app->info_default);
	const char*resume_text=lv_textarea_get_text(app->info_resume);
	const char*display_text=lv_textarea_get_text(app->info_display_order);
	const char*sequence_text=lv_textarea_get_text(app->info_boot_sequence);
	const char*tools_text=lv_textarea_get_text(app->info_tools_order);
	bcd_boot_info info={0};
	bcd_guid*display=NULL,*sequence=NULL,*tools=NULL;
	uint64_t value;
	int result=-1;
	if(!boot_parse_number(timeout,&value)||value>UINT32_MAX){
		boot_info_fail(app,"Invalid timeout");
		return;
	}
	if(*locale&&bcd_locale_validate(locale,strlen(locale))<0){
		boot_info_fail(app,"Invalid language tag");
		return;
	}
	if(boot_info_reference(app,default_text,
		&info.has_default_object,&info.default_object)<0){
		boot_info_fail(app,"Invalid default object reference");
		return;
	}
	if(boot_info_reference(app,resume_text,
		&info.has_resume_object,&info.resume_object)<0){
		boot_info_fail(app,"Invalid resume object reference");
		return;
	}
	if(bcd_guid_list_parse(display_text,&display,&info.display_order_count)<0||
		bcd_guid_list_parse(sequence_text,&sequence,&info.boot_sequence_count)<0||
		bcd_guid_list_parse(tools_text,&tools,&info.tools_display_order_count)<0){
		boot_info_fail(app,"Invalid boot order");
		goto done;
	}
	info.description=(char*)description;
	info.locale=(char*)locale;
	info.has_timeout=true,info.timeout=(uint32_t)value;
	info.display_boot_menu=lv_obj_has_state(app->info_boot_menu,LV_STATE_CHECKED);
	info.no_error_display=lv_obj_has_state(app->info_no_error,LV_STATE_CHECKED);
	info.attempt_resume=lv_obj_has_state(app->info_attempt_resume,LV_STATE_CHECKED);
	info.process_custom_actions_first=
		lv_obj_has_state(app->info_process_actions,LV_STATE_CHECKED);
	info.persist_boot_sequence=
		lv_obj_has_state(app->info_persist_sequence,LV_STATE_CHECKED);
	info.disable_integrity_checks=
		lv_obj_has_state(app->info_integrity,LV_STATE_CHECKED);
	info.display_advanced_options=
		lv_obj_has_state(app->info_advanced_options,LV_STATE_CHECKED);
	info.display_options_edit=
		lv_obj_has_state(app->info_options_edit,LV_STATE_CHECKED);
	info.has_display_order=true,info.display_order=display;
	info.has_boot_sequence=true,info.boot_sequence=sequence;
	info.has_tools_display_order=true,info.tools_display_order=tools;
	if(bcd_boot_info_validate(app->store,&info)<0){
		boot_info_fail(app,"Invalid boot information");
		goto done;
	}
	if(bcd_store_write_boot_info(app->store,&info)<0){
		boot_dialog_fail(app,_("Cannot save boot settings"),errno);
		goto done;
	}
	if(boot_commit(app)<0){
		boot_dialog_fail(app,_("Cannot save boot settings"),errno);
		goto done;
	}
	result=0;
	done:
	bcd_guid_list_free(display);
	bcd_guid_list_free(sequence);
	bcd_guid_list_free(tools);
	if(result==0)boot_dialog_done(app);
}

static void boot_info_configure_list(lv_obj_t*input){
	lv_textarea_set_one_line(input,false);
	lv_obj_set_height(input,aux_m3_dp(72));
}

static void boot_info_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*manager=bcd_store_boot_manager(app->store);
	bcd_boot_info info={0};
	lv_obj_t*tabs,*basic,*flags,*references;
	char text[32],guid[40];
	char*value;
	if(!manager){
		snprintf(app->status,sizeof(app->status),"%s",_("No boot manager"));
		boot_schedule(app);
		return;
	}
	if(bcd_store_read_boot_info(app->store,&info)<0){
		snprintf(app->status,sizeof(app->status),"%s: %s",
			_("Cannot read boot information"),strerror(errno));
		boot_schedule(app);
		return;
	}
	app->dialog_kind=BOOT_CONFIG_DIALOG_INFO;
	app->edit_object=manager,app->input=NULL,app->app_item=NULL;
	app->dialog=aux_m3_dialog(app->screen,_("Boot information"),NULL);
	tabs=boot_dialog_tabs(app);
	basic=boot_dialog_tab(tabs,"Basic");
	flags=boot_dialog_tab(tabs,"Switches");
	references=boot_dialog_tab(tabs,"References");
	app->info_description=boot_dialog_input_on(basic,_("Title"),NULL,
		info.description);
	snprintf(text,sizeof(text),"%u",info.has_timeout?info.timeout:0);
	app->info_timeout=boot_dialog_input_on(basic,_("Timeout"),"0",text);
	app->info_language=boot_dialog_input_on(basic,_("Language"),"en-US",
		info.locale);
	lv_textarea_set_max_length(app->info_language,BCD_LOCALE_MAX_LENGTH);
	app->info_boot_menu=boot_dialog_check_on(flags,_("Display boot menu"),
		info.display_boot_menu);
	app->info_integrity=boot_dialog_check_on(flags,_("Disable integrity checks"),
		info.disable_integrity_checks);
	app->info_no_error=boot_dialog_check_on(flags,_("Suppress boot errors"),
		info.no_error_display);
	app->info_attempt_resume=boot_dialog_check_on(flags,_("Attempt resume"),
		info.attempt_resume);
	app->info_process_actions=boot_dialog_check_on(flags,
		_("Process custom actions first"),
		info.process_custom_actions_first);
	app->info_persist_sequence=boot_dialog_check_on(flags,
		_("Persist boot sequence"),
		info.persist_boot_sequence);
	app->info_advanced_options=boot_dialog_check_on(flags,
		_("Display advanced options"),
		info.display_advanced_options);
	app->info_options_edit=boot_dialog_check_on(flags,
		_("Display options editor"),
		info.display_options_edit);
	guid[0]=0;
	if(info.has_default_object)
		bcd_guid_format(&info.default_object,guid,sizeof(guid));
	app->info_default=boot_dialog_input_on(references,
		_("Default object"),guid,guid);
	guid[0]=0;
	if(info.has_resume_object)
		bcd_guid_format(&info.resume_object,guid,sizeof(guid));
	app->info_resume=boot_dialog_input_on(references,
		_("Resume object"),guid,guid);
	value=bcd_guid_list_text(info.display_order,info.display_order_count);
	app->info_display_order=boot_dialog_input_on(references,
		_("Display order"),NULL,value?value:"");
	boot_info_configure_list(app->info_display_order);
	free(value);
	value=bcd_guid_list_text(info.boot_sequence,info.boot_sequence_count);
	app->info_boot_sequence=boot_dialog_input_on(references,
		_("Boot sequence"),NULL,value?value:"");
	boot_info_configure_list(app->info_boot_sequence);
	free(value);
	value=bcd_guid_list_text(info.tools_display_order,
		info.tools_display_order_count);
	app->info_tools_order=boot_dialog_input_on(references,
		_("Tools display order"),NULL,value?value:"");
	boot_info_configure_list(app->info_tools_order);
	free(value);
	app->dialog_error=aux_m3_text(app->dialog,AUX_M3_TEXT_BODY_SMALL,"");
	lv_obj_set_style_text_color(app->dialog_error,
		aux_m3_scheme_current()->error,0);
	bcd_boot_info_clear(&info);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Save")),
		boot_info_save,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Cancel")),
		boot_dialog_cancel,LV_EVENT_CLICKED,app);
	lv_tabview_set_active(tabs,0,LV_ANIM_OFF);
}

static uint32_t boot_data_selected_element(boot_config_app*app){
	return lv_dropdown_get_selected(app->data_element)?0x21000001:0x11000001;
}

enum{
	BOOT_DATA_BOOT,
	BOOT_DATA_GPT_PARTITION,
	BOOT_DATA_MBR_PARTITION,
	BOOT_DATA_WIM,
	BOOT_DATA_LOCATE,
	BOOT_DATA_VHD,
	BOOT_DATA_GPT_DISK,
	BOOT_DATA_MBR_DISK,
};

static void boot_data_load(boot_config_app*app){
	bcd_object*object=app->edit_object;
	bcd_element*element=object?bcd_object_element_by_type(object,
		boot_data_selected_element(app)):NULL;
	bcd_device*device=element?bcd_element_device(element):NULL;
	char*text=device?bcd_device_text(device):NULL;
	uint32_t type=0;
	lv_textarea_set_text(app->data_disk,"");
	lv_textarea_set_text(app->data_partition,"");
	lv_textarea_set_text(app->data_signature,"");
	lv_textarea_set_text(app->data_offset,"");
	lv_textarea_set_text(app->data_container,"boot");
	lv_textarea_set_text(app->data_path,"");
	lv_textarea_set_text(app->data_options,"");
	if(device){
		bcd_device_kind kind=bcd_device_get_kind(device);
		if(kind==BCD_DEVICE_KIND_MBR_PARTITION||
			kind==BCD_DEVICE_KIND_MBR_DISK){
			char signature[16],offset[32];
			snprintf(signature,sizeof(signature),"%08x",device->disk_signature);
			snprintf(offset,sizeof(offset),"%016llx",
				(unsigned long long)device->partition_offset);
			lv_textarea_set_text(app->data_signature,signature);
			lv_textarea_set_text(app->data_offset,offset);
			type=kind==BCD_DEVICE_KIND_MBR_DISK?BOOT_DATA_MBR_DISK:
				BOOT_DATA_MBR_PARTITION;
		}else if(kind==BCD_DEVICE_KIND_GPT_PARTITION||
			kind==BCD_DEVICE_KIND_GPT_DISK){
			char disk[40],partition[40];
			bcd_guid_format(&device->disk,disk,sizeof(disk));
			bcd_guid_format(&device->partition,partition,sizeof(partition));
			lv_textarea_set_text(app->data_disk,disk);
			lv_textarea_set_text(app->data_partition,partition);
			type=kind==BCD_DEVICE_KIND_GPT_DISK?BOOT_DATA_GPT_DISK:
				BOOT_DATA_GPT_PARTITION;
		}else if(kind==BCD_DEVICE_KIND_LOCATE)type=BOOT_DATA_LOCATE;
		else if(kind==BCD_DEVICE_KIND_WIM)type=BOOT_DATA_WIM;
		else if(kind==BCD_DEVICE_KIND_VHD)type=BOOT_DATA_VHD;
	}
	if((type==BOOT_DATA_WIM||type==BOOT_DATA_VHD)&&text){
		size_t prefix=type==BOOT_DATA_WIM?9:5;
		const char*closing=strchr(text+prefix,']');
		const char*comma=type==BOOT_DATA_WIM&&closing?
			strrchr(closing+1,','):NULL;
		const char*end=type==BOOT_DATA_WIM?comma:text+strlen(text);
		if(closing&&end){
			char*container=strndup(text+prefix,(size_t)(closing-text-prefix));
			char*path=strndup(closing+1,(size_t)(end-closing-1));
			char*options=comma?strndup(comma+1,strlen(comma+1)):strdup("");
			if(container)lv_textarea_set_text(app->data_container,container);
			if(path)lv_textarea_set_text(app->data_path,path);
			if(options)lv_textarea_set_text(app->data_options,options);
			free(container),free(path),free(options);
		}
	}
	lv_dropdown_set_selected(app->data_type,type);
	free(text),bcd_device_free(device);
}

static void boot_data_changed(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	boot_data_load(app);
}

static void boot_data_save(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=app->edit_object;
	uint32_t type=boot_data_selected_element(app);
	uint32_t form=lv_dropdown_get_selected(app->data_type);
	bcd_element*element=object?bcd_object_element_by_type(object,type):NULL;
	char*text=NULL;
	int result=-1;
	if(!object){errno=EINVAL;goto done;}
	switch(form){
	case BOOT_DATA_BOOT:if(!(text=strdup("boot")))goto done;break;
	case BOOT_DATA_GPT_PARTITION:{
		if(asprintf(&text,"partition=%s:%s",
			lv_textarea_get_text(app->data_disk),
			lv_textarea_get_text(app->data_partition))<0)text=NULL;
	}break;
	case BOOT_DATA_MBR_PARTITION:{
		if(asprintf(&text,"partition=mbr:%s:%s",
			lv_textarea_get_text(app->data_signature),
			lv_textarea_get_text(app->data_offset))<0)text=NULL;
	}break;
	case BOOT_DATA_WIM:{
		if(asprintf(&text,"ramdisk=[%s]%s,%s",
			lv_textarea_get_text(app->data_container),
			lv_textarea_get_text(app->data_path),
			lv_textarea_get_text(app->data_options))<0)text=NULL;
	}break;
	case BOOT_DATA_LOCATE:text=strdup("locate=virtualdisk");break;
	case BOOT_DATA_VHD:{
		if(asprintf(&text,"vhd=[%s]%s",
			lv_textarea_get_text(app->data_container),
			lv_textarea_get_text(app->data_path))<0)text=NULL;
	}break;
	case BOOT_DATA_GPT_DISK:{
		if(asprintf(&text,"disk=%s",
			lv_textarea_get_text(app->data_disk))<0)text=NULL;
	}break;
	case BOOT_DATA_MBR_DISK:{
		if(asprintf(&text,"disk=mbr:%s",
			lv_textarea_get_text(app->data_signature))<0)text=NULL;
	}break;
	default:errno=EINVAL;
	}
	if(!text)goto done;
	{
		bcd_device parsed;
		if(bcd_device_parse_text(text,&parsed)<0)goto done;
		bcd_device_clear(&parsed);
	}
	if(!element&&!(element=bcd_object_create_element(object,type)))goto done;
	if(bcd_element_set_device_text(element,text)<0)goto done;
	result=boot_commit(app);
	done:
	free(text);
	if(result<0){
		boot_dialog_fail(app,_("Cannot save boot data"),errno);
		return;
	}
	boot_dialog_done(app);
}

static void boot_data_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	static const char*const elements[]={N_("Application device"),N_("OS device")};
	static const char*const forms[]={
		N_("Current boot"),N_("GPT partition"),N_("MBR partition"),
		N_("WIM image"),N_("Virtual disk locate"),N_("VHD image"),
		N_("GPT disk"),N_("MBR disk"),
	};
	lv_obj_t*tabs,*device,*identifiers,*file;
	if(!object){
		snprintf(app->status,sizeof(app->status),"%s",_("Select a boot entry"));
		boot_schedule(app);
		return;
	}
	app->dialog_kind=BOOT_CONFIG_DIALOG_BOOT_DATA;
	app->edit_object=object,app->input=NULL,app->app_item=NULL;
	app->dialog=aux_m3_dialog(app->screen,_("Boot data"),NULL);
	tabs=boot_dialog_tabs(app);
	device=boot_dialog_tab(tabs,"Device");
	identifiers=boot_dialog_tab(tabs,"Disk");
	file=boot_dialog_tab(tabs,"File");
	app->data_element=boot_dialog_dropdown_on(device,
		_("Element"),elements,2,0);
	app->data_type=boot_dialog_dropdown_on(device,_("Type"),forms,
		sizeof(forms)/sizeof(forms[0]),0);
	app->data_disk=boot_dialog_input_on(device,_("Disk"),
		"{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",NULL);
	app->data_partition=boot_dialog_input_on(device,_("Partition"),
		"{01234567-89ab-cdef-0123-456789abcdef}",NULL);
	app->data_signature=boot_dialog_input_on(identifiers,
		_("MBR signature"),"00000000",NULL);
	app->data_offset=boot_dialog_input_on(identifiers,
		_("MBR offset"),"0000000000000000",NULL);
	app->data_container=boot_dialog_input_on(identifiers,
		_("File container"),"boot",NULL);
	app->data_path=boot_dialog_input_on(file,_("File path"),
		"\\sources\\boot.wim",NULL);
	app->data_options=boot_dialog_input_on(file,_("WIM options"),
		"{00000000-0000-0000-0000-000000000000}",NULL);
	lv_obj_add_event_cb(app->data_element,boot_data_changed,LV_EVENT_VALUE_CHANGED,app);
	lv_obj_add_event_cb(app->data_type,boot_data_changed,LV_EVENT_VALUE_CHANGED,app);
	boot_data_load(app);
	if(bcd_object_element_by_type(object,0x21000001))
		lv_dropdown_set_selected(app->data_element,1);
	boot_data_load(app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Save")),
		boot_data_save,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Cancel")),
		boot_dialog_cancel,LV_EVENT_CLICKED,app);
	lv_tabview_set_active(tabs,0,LV_ANIM_OFF);
}

static void boot_extra_save(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	static boot_config_efi_data efi;
	static boot_config_linux_data linux_data;
	static boot_config_memory_region region;
	int result=-1;
	memset(&efi,0,sizeof(efi));
	memset(&linux_data,0,sizeof(linux_data));
	memset(&region,0,sizeof(region));
	if(app->dialog_kind==BOOT_CONFIG_DIALOG_EFI_EXTRA){
		strlcpy(efi.path,lv_textarea_get_text(app->extra_path),sizeof(efi.path));
		strlcpy(efi.firmware_volume_guid,
			lv_textarea_get_text(app->extra_guid),sizeof(efi.firmware_volume_guid));
		strlcpy(efi.options,lv_textarea_get_text(app->extra_options),
			sizeof(efi.options));
		efi.options_widechar=lv_obj_has_state(app->extra_widechar,LV_STATE_CHECKED);
		result=boot_config_efi_data_validate(&efi);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_LINUX_EXTRA){
		strlcpy(linux_data.abootimg,lv_textarea_get_text(app->extra_path),
			sizeof(linux_data.abootimg));
		strlcpy(linux_data.kernel,lv_textarea_get_text(app->extra_kernel),
			sizeof(linux_data.kernel));
		strlcpy(linux_data.dtb,lv_textarea_get_text(app->extra_dtb),
			sizeof(linux_data.dtb));
		strlcpy(linux_data.cmdline,lv_textarea_get_text(app->extra_cmdline),
			sizeof(linux_data.cmdline));
		linux_data.initrd_count=1;
		strlcpy(linux_data.initrd[0],lv_textarea_get_text(app->extra_initrd),
			sizeof(linux_data.initrd[0]));
		linux_data.dtbo_count=1;
		strlcpy(linux_data.dtbo[0],lv_textarea_get_text(app->extra_dtbo),
			sizeof(linux_data.dtbo[0]));
		result=boot_config_linux_data_validate(&linux_data);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_MEMORY_REGION){
		char*end;
		errno=0;
		region.base=strtoull(lv_textarea_get_text(app->extra_region_base),&end,16);
		if(errno||!*end)goto invalid;
		region.size=strtoull(lv_textarea_get_text(app->extra_region_size),&end,16);
		if(errno||!*end)goto invalid;
		result=boot_config_memory_region_validate(&region);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_UEFI_OPTION){
		char*end;
		unsigned long option=strtoul(lv_textarea_get_text(app->extra_uefi_option),
			&end,16);
		if(errno||!*end||option>0xffff)goto invalid;
		result=0;
	}
	if(result<0)goto invalid;
	if(!object){errno=EINVAL;goto invalid;}
	if(app->dialog_kind==BOOT_CONFIG_DIALOG_EFI_EXTRA){
		char text[BOOT_CONFIG_TEXT_MAX];
		snprintf(text,sizeof(text),"%s|%s|%s|%u",efi.path,
			efi.firmware_volume_guid,efi.options,efi.options_widechar);
		result=bcd_object_set_string(object,0x12000030,text);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_LINUX_EXTRA){
		char text[BOOT_CONFIG_TEXT_MAX*2U];
		snprintf(text,sizeof(text),"%s|%s|%s|%s|%s|%s",linux_data.abootimg,
			linux_data.kernel,linux_data.initrd[0],linux_data.dtbo[0],
			linux_data.dtb,linux_data.cmdline);
		result=bcd_object_set_string(object,0x12000030,text);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_MEMORY_REGION){
		char text[64];
		snprintf(text,sizeof(text),"0x%llx:0x%llx",
			(unsigned long long)region.base,(unsigned long long)region.size);
		result=bcd_object_set_string(object,0x12000030,text);
	}else if(app->dialog_kind==BOOT_CONFIG_DIALOG_UEFI_OPTION){
		char text[32];
		snprintf(text,sizeof(text),"uefi:%s",
			lv_textarea_get_text(app->extra_uefi_option));
		result=bcd_object_set_string(object,0x12000030,text);
	}
	if(result<0)goto invalid;
	result=boot_commit(app);
	if(result<0)goto invalid;
	boot_dialog_done(app);
	return;
invalid:
	boot_dialog_fail(app,_("Cannot save boot data"),errno?:EINVAL);
}

static void boot_extra_changed(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	static const boot_config_dialog_kind kinds[]={
		BOOT_CONFIG_DIALOG_EFI_EXTRA,BOOT_CONFIG_DIALOG_LINUX_EXTRA,
		BOOT_CONFIG_DIALOG_MEMORY_REGION,BOOT_CONFIG_DIALOG_UEFI_OPTION,
	};
	size_t selected=lv_dropdown_get_selected(app->extra_kind);
	if(selected<sizeof(kinds)/sizeof(*kinds))app->dialog_kind=kinds[selected];
}

static void boot_extra_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	static const char*const kinds[]={
		N_("EFI"),N_("Linux"),N_("Memory region"),N_("UEFI option"),
	};
	if(!app->open||!boot_selected(app)){
		snprintf(app->status,sizeof(app->status),"%s",_("Select a boot entry"));
		boot_schedule(app);
		return;
	}
	app->dialog_kind=BOOT_CONFIG_DIALOG_EFI_EXTRA;
	app->dialog=aux_m3_dialog(app->screen,_("Extra boot data"),NULL);
	app->extra_kind=boot_dialog_dropdown(app,_("Form"),kinds,4,0);
	lv_obj_add_event_cb(app->extra_kind,boot_extra_changed,LV_EVENT_VALUE_CHANGED,app);
	app->extra_path=boot_dialog_input(app,_("Path"),NULL,NULL);
	app->extra_guid=boot_dialog_input(app,_("Firmware volume GUID"),NULL,NULL);
	app->extra_options=boot_dialog_input(app,_("Options"),NULL,NULL);
	app->extra_widechar=boot_dialog_check(app,_("Wide-character options"),false);
	app->extra_kernel=boot_dialog_input(app,_("Kernel"),NULL,NULL);
	app->extra_initrd=boot_dialog_input(app,_("Initramfs"),NULL,NULL);
	app->extra_dtbo=boot_dialog_input(app,_("Device tree overlay"),NULL,NULL);
	app->extra_dtb=boot_dialog_input(app,_("Device tree blob"),NULL,NULL);
	app->extra_cmdline=boot_dialog_input(app,_("Command line"),NULL,NULL);
	app->extra_region_base=boot_dialog_input(app,_("Memory base"),_(
		"0x1000"),NULL);
	app->extra_region_size=boot_dialog_input(app,_("Memory size"),_("0x1000"),NULL);
	app->extra_uefi_option=boot_dialog_input(app,_("UEFI option"),NULL,NULL);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Save")),
		boot_extra_save,LV_EVENT_CLICKED,app);
	lv_obj_add_event_cb(aux_m3_dialog_action(app->dialog,_("Cancel")),
		boot_dialog_cancel,LV_EVENT_CLICKED,app);
}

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
	case BOOT_CONFIG_DIALOG_LOCALE:
		if(*value&&bcd_locale_validate(value,strlen(value))<0){
			if(app->dialog_error)lv_label_set_text(
				app->dialog_error,_("Invalid language tag"));
			return;
		}
		if(*value){
			if(object)result=bcd_object_set_string(object,0x12000005,value);
		}else if(object){
			bcd_element*element=bcd_object_element_by_type(object,0x12000005);
			result=element?bcd_object_delete_element(object,element):0;
		}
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
	if(result<0){
		boot_dialog_fail(app,_("Cannot save boot setting"),errno);
		return;
	}
	aux_m3_dialog_close(app->dialog);
	app->dialog=NULL,app->input=NULL,app->dialog_error=NULL,app->edit_object=NULL;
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

static void boot_edit_locale_clicked(lv_event_t*event){
	boot_config_app*app=lv_event_get_user_data(event);
	bcd_object*object=boot_selected(app);
	bcd_element*element=object?bcd_object_element_by_type(object,0x12000005):NULL;
	char*locale=NULL;
	bool invalid=false;
	if(element){
		size_t length=0;
		void*data=bcd_element_data(element,&length);
		if(data&&bcd_locale_validate_utf16(data,length)==0)
			locale=bcd_element_string(element);
		free(data);
		if(!locale||strlen(locale)>BCD_LOCALE_MAX_LENGTH)
			free(locale),locale=NULL,invalid=true;
	}
	boot_open_edit_dialog(app,BOOT_CONFIG_DIALOG_LOCALE,_("Edit language"),
		_("Language"),locale);
	if(invalid&&app->dialog_error)lv_label_set_text(app->dialog_error,
		_("Stored language is invalid"));
	free(locale);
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
	boot_toolbar_button(toolbar,LV_SYMBOL_LIST,_("Items"),_("Edit application items"),
		boot_app_items_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_SETTINGS,_("Settings"),
		_("Edit boot settings"),boot_info_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_DRIVE,_("Boot data"),_("Edit boot data"),
		boot_data_clicked,app);
	boot_toolbar_button(toolbar,LV_SYMBOL_EDIT,_("Extra data"),
		_("Edit EFI, Linux, memory and UEFI option data"),
		boot_extra_clicked,app);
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
	/* Rows past the bottom stay reachable: the pane scrolls to show them. */
	lv_obj_add_flag(detail,LV_OBJ_FLAG_SCROLLABLE);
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
		aux_lv_set_accessible_name(item,_("Edit description"));
		lv_obj_add_event_cb(item,boot_edit_description_clicked,LV_EVENT_CLICKED,app);
		item=aux_m3_list_item(detail,LV_SYMBOL_FILE,_("Path"),NULL);
		aux_m3_list_item_chevron(item);
		aux_lv_set_accessible_name(item,_("Edit path"));
		lv_obj_add_event_cb(item,boot_edit_path_clicked,LV_EVENT_CLICKED,app);
		item=aux_m3_list_item(detail,LV_SYMBOL_LIST,_("Language"),NULL);
		aux_m3_list_item_chevron(item);
		aux_lv_set_accessible_name(item,_("Edit language"));
		lv_obj_add_event_cb(item,boot_edit_locale_clicked,LV_EVENT_CLICKED,app);
		item=aux_m3_list_item(detail,LV_SYMBOL_DRIVE,_("Device"),NULL);
		aux_m3_list_item_chevron(item);
		aux_lv_set_accessible_name(item,_("Edit device"));
		lv_obj_add_event_cb(item,boot_edit_device_clicked,LV_EVENT_CLICKED,app);
	}
	item=aux_m3_text(screen,AUX_M3_TEXT_BODY_SMALL,
		app->status[0]?app->status:app->selected);
	aux_m3_text_set_variant(item);
	lv_label_set_long_mode(item,LV_LABEL_LONG_DOT);
}
