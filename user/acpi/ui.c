/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define ACPI_ERROR_MAX 160U

static const acpi_table_entry*acpi_selected_entry(acpi_ui*ui){
	if(!ui||ui->selected>=ui->count)return NULL;
	return &ui->entries[ui->selected];
}

static void acpi_set_status(acpi_ui*ui,const char*text,bool error){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text);
	lv_obj_set_style_text_color(ui->status,
		error?aux_m3_scheme_current()->error:aux_m3_scheme_current()->on_surface,0);
}

static void acpi_clear_rows(acpi_ui*ui){
	if(ui->list)lv_obj_clean(ui->list);
	free(ui->items);
	ui->items=NULL,ui->item_count=0,ui->item_capacity=0;
	ui->selected=ACPI_SELECTED_NONE;
}

static void acpi_dialog_close(acpi_ui*ui){
	if(!ui->dialog)return;
	aux_m3_dialog_close(ui->dialog);
	ui->dialog=NULL,ui->dialog_path=NULL,ui->dialog_error=NULL;
}

static void acpi_dialog_cancel(lv_event_t*event){
	acpi_dialog_close(lv_event_get_user_data(event));
}

static void acpi_save_clicked(lv_event_t*event){
	acpi_ui*ui=lv_event_get_user_data(event);
	const acpi_table_entry*entry=acpi_selected_entry(ui);
	char error[ACPI_ERROR_MAX]="";
	char done[ACPI_ERROR_MAX];
	const char*path=ui->dialog_path?
		lv_textarea_get_text(aux_m3_text_field_input(ui->dialog_path)):"";
	if(!entry){acpi_dialog_close(ui);return;}
	if(acpi_table_save(entry->path,path,error,sizeof(error))<0){
		if(ui->dialog_error)lv_label_set_text(ui->dialog_error,error);
		return;
	}
	/* path is the text of a field that goes with the dialog. */
	snprintf(done,sizeof(done),_("Saved %s to %s"),entry->signature,path);
	acpi_dialog_close(ui);
	acpi_set_status(ui,done,false);
}

static void acpi_row_clicked(lv_event_t*event){
	acpi_ui*ui=lv_event_get_user_data(event);
	uintptr_t encoded=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	const acpi_table_entry*entry;
	lv_obj_t*button,*field;
	char detail[ACPI_TABLE_OEM_ID_MAX+ACPI_TABLE_OEM_TABLE_ID_MAX+64U];
	char suggestion[ACPI_TABLE_PATH_MAX];
	if(!encoded||(size_t)(encoded-1U)>=ui->count)return;
	ui->selected=(size_t)(encoded-1U);
	entry=&ui->entries[ui->selected];
	if(ui->dialog)acpi_dialog_close(ui);
	snprintf(detail,sizeof(detail),_("%u bytes  ·  revision %u  ·  %s %s"),
		entry->length,entry->revision,entry->oem_id,entry->oem_table_id);
	aux_m3_hold(&ui->dialog,aux_m3_dialog(ui->screen,entry->signature,detail));
	snprintf(suggestion,sizeof(suggestion),"/tmp/%s.aml",entry->signature);
	field=aux_m3_text_field(ui->dialog,_("Save to"),suggestion);
	aux_m3_hold(&ui->dialog_path,field);
	lv_textarea_set_text(aux_m3_text_field_input(field),suggestion);
	aux_m3_hold(&ui->dialog_error,
		aux_m3_text(ui->dialog,AUX_M3_TEXT_BODY_SMALL,""));
	lv_obj_set_style_text_color(ui->dialog_error,aux_m3_scheme_current()->error,0);
	button=aux_m3_dialog_action(ui->dialog,_("Cancel"));
	lv_obj_add_event_cb(button,acpi_dialog_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->dialog,_("Save"));
	lv_obj_add_event_cb(button,acpi_save_clicked,LV_EVENT_CLICKED,ui);
}

void acpi_ui_show(acpi_ui*ui){
	acpi_clear_rows(ui);
	if(!ui->count){
		char text[96];
		lv_obj_t*empty;
		snprintf(text,sizeof(text),"%s",_("No ACPI tables found"));
		acpi_set_status(ui,_("0 tables"),false);
		empty=aux_m3_list_item(ui->list,LV_SYMBOL_LIST,text,NULL);
		if(empty)lv_obj_remove_flag(empty,LV_OBJ_FLAG_CLICKABLE);
		return;
	}
	if(ui->count>ui->item_capacity){
		lv_obj_t**items=realloc(ui->items,ui->count*sizeof(*items));
		if(!items){
			acpi_set_status(ui,strerror(ENOMEM),true);
			return;
		}
		ui->items=items,ui->item_capacity=ui->count;
	}
	for(size_t index=0;index<ui->count;index++){
		const acpi_table_entry*entry=&ui->entries[index];
		char supporting[ACPI_TABLE_OEM_ID_MAX+ACPI_TABLE_OEM_TABLE_ID_MAX+32U];
		lv_obj_t*item;
		snprintf(supporting,sizeof(supporting),"revision %u  ·  %u bytes  ·  %s",
			entry->revision,entry->length,entry->oem_table_id);
		item=aux_m3_list_item(ui->list,LV_SYMBOL_FILE,entry->signature,
			supporting);
		if(!item)continue;
		lv_obj_set_user_data(item,(void*)(uintptr_t)(index+1U));
		lv_obj_add_event_cb(item,acpi_row_clicked,LV_EVENT_CLICKED,ui);
		ui->items[ui->item_count++]=item;
	}
	{
		char summary[96];
		if(ui->rejected)
			snprintf(summary,sizeof(summary),_("%zu tables  ·  %zu unreadable"),
				ui->count,ui->rejected);
		else snprintf(summary,sizeof(summary),_("%zu tables"),ui->count);
		acpi_set_status(ui,summary,false);
	}
}

static void acpi_reload(acpi_ui*ui){
	char text[ACPI_ERROR_MAX];
	const char*summary;
	int error;
	if(acpi_tables_scan(ACPI_TABLE_DIR,ui->entries,ACPI_ENTRY_MAX,
		&ui->count,&ui->rejected)==0){
		acpi_ui_show(ui);
		return;
	}
	error=errno;
	ui->count=0,ui->rejected=0;
	if(error==ENOENT)
		summary=_("No ACPI tables: the firmware boots from a device tree");
	else{
		snprintf(text,sizeof(text),_("Read ACPI tables failed: %s"),
			strerror(error));
		summary=text;
	}
	acpi_clear_rows(ui);
	acpi_set_status(ui,error==ENOENT?_("0 tables"):summary,error!=ENOENT);
	{
		lv_obj_t*empty=aux_m3_list_item(ui->list,LV_SYMBOL_LIST,summary,NULL);
		if(empty)lv_obj_remove_flag(empty,LV_OBJ_FLAG_CLICKABLE);
	}
}

static void acpi_refresh_clicked(lv_event_t*event){
	acpi_reload(lv_event_get_user_data(event));
}

void acpi_ui_init(acpi_ui*ui){
	memset(ui,0,sizeof(*ui));
	ui->selected=ACPI_SELECTED_NONE;
}

void acpi_ui_destroy(acpi_ui*ui){
	if(!ui)return;
	acpi_dialog_close(ui);
	acpi_clear_rows(ui);
}

void acpi_ui_build(lv_obj_t*screen,void*opaque){
	acpi_ui*ui=opaque;
	lv_obj_t*bar,*page,*footer,*button;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,ui->title);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	(void)aux_lv_set_accessible_name(button,_("Refresh"));
	lv_obj_add_event_cb(button,acpi_refresh_clicked,LV_EVENT_CLICKED,ui);
	footer=lv_obj_create(screen);
	lv_obj_remove_style_all(footer);
	lv_obj_set_size(footer,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_pad_hor(footer,aux_m3_dp(16),0);
	lv_obj_set_style_pad_ver(footer,aux_m3_dp(8),0);
	aux_m3_hold(&ui->status,aux_m3_text(footer,AUX_M3_TEXT_LABEL,""));
	aux_m3_text_set_variant(ui->status);
	page=aux_m3_page(screen);
	aux_m3_hold(&ui->list,aux_m3_list(page));
	lv_obj_set_width(ui->list,LV_PCT(100));
	acpi_reload(ui);
}

int acpi_ui_event(const struct window_event*event,void*opaque){
	acpi_ui*ui=opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
	   event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
	   event->input.input_value==1){
		if(ui&&ui->dialog){acpi_dialog_close(ui);return AUX_LV_APP_EVENT_NONE;}
		return AUX_LV_APP_EVENT_QUIT;
	}
	return AUX_LV_APP_EVENT_NONE;
}
