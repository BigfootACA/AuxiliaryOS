/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"clipboard-private.h"
#include<conf.h>
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static gui_window_client*clipboard_client(void){
	aux_lv_window*window=aux_lv_window_for_display(lv_display_get_default());
	return window?aux_lv_window_client(window):NULL;
}

static void clipboard_set_status(clipboard_ui*ui,const char*text,bool error){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text);
	lv_obj_set_style_text_color(ui->status,
		error?aux_m3_scheme_current()->error:aux_m3_scheme_current()->on_surface,0);
}

static void clipboard_system_replace(clipboard_ui*ui,char*text,size_t length){
	free(ui->system_text);
	ui->system_text=text,ui->system_length=length;
}

static int clipboard_system_load(clipboard_ui*ui){
	gui_window_client*client=clipboard_client();
	gui_window_clipboard_status status;
	gui_window_clipboard_read read;
	char*copy;
	if(!client||!(client->caps.features&WINDOW_FEATURE_CLIPBOARD))return 0;
	for(unsigned attempt=0;attempt<3;attempt++){
		if(gui_window_client_clipboard_query(client,&status)<0)return -1;
		if(status.format==WINDOW_CLIPBOARD_FORMAT_NONE){
			clipboard_system_replace(ui,NULL,0);
			return 0;
		}
		if(status.length>SIZE_MAX-1U){errno=EOVERFLOW;return -1;}
		if(!(copy=malloc((size_t)status.length+1U)))return -1;
		if(gui_window_client_clipboard_read_text(
			client,status.generation,copy,(size_t)status.length,false,&read
		)<0){
			int saved=errno;
			free(copy);
			if(saved==EAGAIN||saved==ENOSPC)continue;
			errno=saved;
			return -1;
		}
		if(read.generation!=status.generation||read.length!=status.length||
		   read.copied!=status.length){free(copy);errno=EPROTO;return -1;}
		copy[read.copied]=0;
		clipboard_system_replace(ui,copy,(size_t)read.copied);
		return 0;
	}
	errno=EAGAIN;
	return -1;
}

static int clipboard_system_set(clipboard_ui*ui,const char*text,size_t length){
	(void)ui;
	gui_window_client*client=clipboard_client();
	uint64_t generation=0;
	if(!client||!(client->caps.features&WINDOW_FEATURE_CLIPBOARD))return 0;
	if(gui_window_client_clipboard_set_text(client,text,length,&generation)<0)
		return -1;
	(void)generation;
	return 0;
}

static int clipboard_history_load(clipboard_ui*ui){
	ipcbus_value*value=NULL;
	int bus,result=0;
	if((bus=ipcbus_create())<0)return -1;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,&value)<0){
		if(errno!=ENOENT)result=-1;
	}else if(clipboard_history_from_value(&ui->history,value)<0)result=-1;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	return result;
}

static int clipboard_history_save(const clipboard_history*history,void*opaque){
	ipcbus_value*value;
	int bus,result,saved;
	(void)opaque;
	if(!(value=clipboard_history_to_value(history)))return -1;
	if((bus=ipcbus_create())<0){ipcbus_value_free(value);return -1;}
	result=conf_set(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,value);
	saved=errno;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	if(result<0)errno=saved;
	return result;
}

static void clipboard_clear_rows(clipboard_ui*ui){
	if(ui->list)lv_obj_clean(ui->list);
	free(ui->items);
	ui->items=NULL,ui->item_count=0,ui->item_capacity=0;
}

static void clipboard_actions(clipboard_ui*ui){
	bool selected=ui->selected<ui->history.count;
	lv_obj_t*actions[]={ui->use,ui->edit,ui->remove};
	for(size_t index=0;index<sizeof(actions)/sizeof(actions[0]);index++){
		if(!actions[index])continue;
		if(selected)lv_obj_remove_state(actions[index],LV_STATE_DISABLED);
		else lv_obj_add_state(actions[index],LV_STATE_DISABLED);
	}
	if (ui->clear) {
		if (ui->history.count)
			lv_obj_remove_state(ui->clear, LV_STATE_DISABLED);
		else
			lv_obj_add_state(ui->clear, LV_STATE_DISABLED);
	}
}

static void clipboard_select(clipboard_ui*ui,size_t index){
	ui->selected=index<ui->history.count?index:CLIPBOARD_SELECTED_NONE;
	for(size_t row=0;row<ui->item_count;row++)
		if(ui->items[row])
			aux_m3_list_item_set_selected(ui->items[row],row==ui->selected);
	clipboard_actions(ui);
}

static void clipboard_row_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	uintptr_t encoded=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	if(encoded)clipboard_select(ui,(size_t)encoded-1U);
}

static void clipboard_rebuild(clipboard_ui*ui){
	char summary[64];
	size_t visible=ui->history.count;
	clipboard_clear_rows(ui);
	if (!visible) {
		lv_obj_t *empty = aux_m3_list_item(ui->list, LV_SYMBOL_COPY,
			_("No clipboard items"),
			_("Add a selection or copy text from another application"));

		if (empty)
			lv_obj_remove_flag(empty, LV_OBJ_FLAG_CLICKABLE);
		clipboard_select(ui, CLIPBOARD_SELECTED_NONE);
		clipboard_set_status(ui, _("0 items"), false);
		return;
	}
	if(visible>ui->item_capacity){
		lv_obj_t**items=realloc(ui->items,visible*sizeof(*items));
		if(!items){clipboard_set_status(ui,strerror(ENOMEM),true);return;}
		ui->items=items,ui->item_capacity=visible;
	}
	for(size_t index=0;index<visible;index++){
		const char*text=clipboard_history_at(&ui->history,index);
		char supporting[48];
		lv_obj_t*item;
		snprintf(supporting,sizeof(supporting),_("%zu characters"),
			strlen(text));
		item=aux_m3_list_item(ui->list,LV_SYMBOL_COPY,text,supporting);
		if(!item)continue;
		lv_obj_set_user_data(item,(void*)(uintptr_t)(index+1U));
		lv_obj_add_event_cb(item,clipboard_row_clicked,LV_EVENT_CLICKED,ui);
		ui->items[ui->item_count++]=item;
	}
	snprintf(summary,sizeof(summary),_("%zu clipboard items"),visible);
	clipboard_set_status(ui,summary,false);
	clipboard_select(ui,ui->selected<ui->history.count?ui->selected:0);
}

static void clipboard_dialog_save(lv_event_t*event);

static void clipboard_dialog_close(clipboard_ui*ui){
	if(!ui->dialog)return;
	aux_m3_dialog_close(ui->dialog);
	ui->dialog=NULL,ui->dialog_text=NULL,ui->dialog_error=NULL;
	ui->edit_index=CLIPBOARD_SELECTED_NONE;
}

static void clipboard_dialog_cancel(lv_event_t*event){
	clipboard_dialog_close(lv_event_get_user_data(event));
}

static void clipboard_open_editor(
	clipboard_ui*ui,const char*title,const char*initial,size_t edit_index
){
	lv_obj_t*field,*button;
	if(ui->dialog)return;
	ui->edit_index=edit_index;
	ui->dialog = aux_m3_dialog(ui->screen, title, NULL);
	field = aux_m3_text_field(ui->dialog, _("Text"), "");
	ui->dialog_text = aux_m3_text_field_input(field);
	lv_textarea_set_one_line(ui->dialog_text, false);
	lv_obj_set_height(ui->dialog_text, aux_m3_dp(96));
	if (initial)
		lv_textarea_set_text(ui->dialog_text, initial);
	lv_group_focus_obj(ui->dialog_text);
	ui->dialog_error = aux_m3_text(ui->dialog, AUX_M3_TEXT_BODY_SMALL, "");
	lv_obj_set_style_text_color(ui->dialog_error, aux_m3_scheme_current()->error, 0);
	lv_obj_set_width(ui->dialog_error, LV_PCT(100));
	lv_label_set_long_mode(ui->dialog_error, LV_LABEL_LONG_WRAP);
	lv_obj_add_flag(ui->dialog_error, LV_OBJ_FLAG_HIDDEN);
	button=aux_m3_dialog_action(ui->dialog,_("Cancel"));
	lv_obj_add_event_cb(button,clipboard_dialog_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->dialog,_("Save"));
	lv_obj_add_event_cb(button,clipboard_dialog_save,LV_EVENT_CLICKED,ui);
}

static void clipboard_dialog_save(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	const char*text=lv_textarea_get_text(ui->dialog_text);
	size_t length=strlen(text);
	clipboard_history staged;
	int result;
	if (!length) {
		if (ui->dialog_error) {
			lv_label_set_text(ui->dialog_error, _("Enter some text"));
			lv_obj_remove_flag(ui->dialog_error, LV_OBJ_FLAG_HIDDEN);
		}
		return;
	}
	if (length > CLIPBOARD_ITEM_MAX) {
		if (ui->dialog_error) {
			lv_label_set_text(ui->dialog_error, strerror(E2BIG));
			lv_obj_remove_flag(ui->dialog_error, LV_OBJ_FLAG_HIDDEN);
		}
		return;
	}
	clipboard_history_init(&staged);
	if(clipboard_history_clone(&staged,&ui->history)<0)goto failed;
	if(ui->edit_index==CLIPBOARD_SELECTED_NONE){
		result=clipboard_history_push(&staged,text,length);
	}else result=clipboard_history_set(&staged,ui->edit_index,text,length);
	if(result<0||clipboard_history_commit(&ui->history,&staged,
		clipboard_history_save,NULL)<0)goto failed;
	if(ui->edit_index==CLIPBOARD_SELECTED_NONE)ui->selected=0;
	if(clipboard_system_set(ui,text,length)<0)goto failed;
	clipboard_dialog_close(ui);
	clipboard_rebuild(ui);
	aux_m3_snackbar_show(ui->screen ? lv_obj_get_display(ui->screen) : NULL,
			     _("Saved to clipboard"), NULL, NULL, NULL, 2500);
	return;
failed:
	{
		int saved=errno;
		clipboard_history_destroy(&staged);
		clipboard_rebuild(ui);
		if (ui->dialog_error) {
			lv_label_set_text(ui->dialog_error, strerror(saved));
			lv_obj_remove_flag(ui->dialog_error, LV_OBJ_FLAG_HIDDEN);
		}
	}
}

static void clipboard_add_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	clipboard_open_editor(ui,_("Add into clipboard"),ui->system_text,
		CLIPBOARD_SELECTED_NONE);
}

static void clipboard_edit_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	const char*text;
	if(ui->selected>=ui->history.count){
		clipboard_set_status(ui,_("Select a clipboard item"),true);
		return;
	}
	text=clipboard_history_at(&ui->history,ui->selected);
	clipboard_open_editor(ui,_("Edit clipboard item"),text,ui->selected);
}

static void clipboard_use_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	const char*text;
	if(ui->selected>=ui->history.count){
		clipboard_set_status(ui,_("Select a clipboard item"),true);
		return;
	}
	text=clipboard_history_at(&ui->history,ui->selected);
	{
		char*saved=strdup(text);
		if(!saved){clipboard_set_status(ui,strerror(ENOMEM),true);return;}
		if(clipboard_system_set(ui,text,strlen(text))<0){
			free(saved);
			clipboard_set_status(ui,strerror(errno),true);
			return;
		}
		clipboard_system_replace(ui,saved,strlen(text));
	}
	clipboard_set_status(ui,_("Copied to the clipboard"),false);
	aux_m3_snackbar_show(ui->screen ? lv_obj_get_display(ui->screen) : NULL,
			     _("Copied to the clipboard"),
			     NULL, NULL, NULL, 2500);
}


static void clipboard_delete_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	clipboard_history staged;
	if(ui->selected>=ui->history.count){
		clipboard_set_status(ui,_("Select a clipboard item"),true);
		return;
	}
	clipboard_history_init(&staged);
	if(clipboard_history_clone(&staged,&ui->history)<0||
	   clipboard_history_remove(&staged,ui->selected)<0||
	   clipboard_history_commit(&ui->history,&staged,clipboard_history_save,NULL)<0){
		int saved=errno;
		clipboard_history_destroy(&staged);
		clipboard_set_status(ui,strerror(saved),true);
		return;
	}
	ui->selected=CLIPBOARD_SELECTED_NONE;
	clipboard_rebuild(ui);
	aux_m3_snackbar_show(ui->screen ? lv_obj_get_display(ui->screen) : NULL,
			     _("Clipboard item removed"),
			     NULL, NULL, NULL, 2500);
}

static void clipboard_clear_clicked(lv_event_t*event){
	clipboard_ui*ui=lv_event_get_user_data(event);
	clipboard_history staged;
	clipboard_history_init(&staged);
	if(clipboard_history_commit(&ui->history,&staged,clipboard_history_save,NULL)<0){
		clipboard_set_status(ui,strerror(errno),true);
		return;
	}
	if(clipboard_system_set(ui,NULL,0)<0){
		int saved=errno;
		ui->selected=CLIPBOARD_SELECTED_NONE;
		clipboard_rebuild(ui);
		clipboard_set_status(ui,strerror(saved),true);
		return;
	}
	clipboard_system_replace(ui,NULL,0);
	ui->selected=CLIPBOARD_SELECTED_NONE;
	clipboard_rebuild(ui);
	clipboard_set_status(ui,_("Clipboard cleared"),false);
	aux_m3_snackbar_show(ui->screen ? lv_obj_get_display(ui->screen) : NULL,
			     _("Clipboard cleared"), NULL, NULL, NULL, 2500);
}

static void clipboard_reload(clipboard_ui*ui){
	clipboard_history_destroy(&ui->history);
	if(clipboard_history_load(ui)<0)
		clipboard_set_status(ui,strerror(errno),true);
	if(clipboard_system_load(ui)<0)
		clipboard_set_status(ui,strerror(errno),true);
	clipboard_rebuild(ui);
}

static void clipboard_reload_clicked(lv_event_t*event){
	clipboard_reload(lv_event_get_user_data(event));
}

void clipboard_ui_init(clipboard_ui*ui){
	memset(ui,0,sizeof(*ui));
	ui->selected=CLIPBOARD_SELECTED_NONE;
	ui->edit_index=CLIPBOARD_SELECTED_NONE;
	clipboard_history_init(&ui->history);
}

void clipboard_ui_destroy(clipboard_ui*ui){
	if(!ui)return;
	clipboard_dialog_close(ui);
	clipboard_clear_rows(ui);
	clipboard_history_destroy(&ui->history);
	free(ui->system_text);
	ui->system_text=NULL,ui->system_length=0;
}

void clipboard_ui_build(lv_obj_t*screen,void*opaque){
	clipboard_ui*ui=opaque;
	lv_obj_t*bar,*page,*footer,*button;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,ui->title);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_PLUS,NULL);
	(void)aux_lv_set_accessible_name(button,_("Add into clipboard"));
	lv_obj_add_event_cb(button,clipboard_add_clicked,LV_EVENT_CLICKED,ui);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	(void)aux_lv_set_accessible_name(button,_("Reload"));
	lv_obj_add_event_cb(button,clipboard_reload_clicked,LV_EVENT_CLICKED,ui);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();

	ui->status = aux_m3_text(screen, AUX_M3_TEXT_BODY_SMALL, "");
	aux_m3_text_set_variant(ui->status);
	lv_obj_set_width(ui->status, LV_PCT(100));
	lv_obj_set_style_bg_color(ui->status, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(ui->status, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(ui->status, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(ui->status, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(ui->status, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_pad_hor(ui->status, aux_m3_dp(16), 0);
	lv_obj_set_style_pad_ver(ui->status, aux_m3_dp(8), 0);
	page = aux_m3_page(screen);
	lv_obj_set_flex_grow(page, 1);
	ui->list = aux_m3_list(page);
	lv_obj_set_width(ui->list, LV_PCT(100));
	footer = lv_obj_create(screen);
	lv_obj_remove_style_all(footer);
	lv_obj_set_size(footer, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(footer, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(footer, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(footer, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(footer, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, 0);
	lv_obj_set_style_pad_hor(footer, aux_m3_dp(16), 0);
	lv_obj_set_style_pad_ver(footer, aux_m3_dp(10), 0);
	lv_obj_set_style_pad_column(footer, aux_m3_dp(8), 0);
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
			      LV_FLEX_ALIGN_CENTER);
	ui->use=aux_m3_button(footer,AUX_M3_BUTTON_TEXT,_("Use"),NULL);
	lv_obj_add_event_cb(ui->use,clipboard_use_clicked,LV_EVENT_CLICKED,ui);
	ui->edit=aux_m3_button(footer,AUX_M3_BUTTON_TEXT,_("Edit"),NULL);
	lv_obj_add_event_cb(ui->edit,clipboard_edit_clicked,LV_EVENT_CLICKED,ui);
	ui->remove=aux_m3_button(footer,AUX_M3_BUTTON_TEXT,_("Delete"),NULL);
	lv_obj_add_event_cb(ui->remove,clipboard_delete_clicked,LV_EVENT_CLICKED,ui);
	ui->clear=aux_m3_button(footer,AUX_M3_BUTTON_TEXT,_("Clear"),NULL);
	lv_obj_add_event_cb(ui->clear,clipboard_clear_clicked,LV_EVENT_CLICKED,ui);
	clipboard_reload(ui);
}

int clipboard_ui_event(const struct window_event*event,void*opaque){
	clipboard_ui*ui=opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
	   event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
	   event->input.input_value==1){
		if(ui&&ui->dialog){clipboard_dialog_close(ui);return AUX_LV_APP_EVENT_NONE;}
		return AUX_LV_APP_EVENT_QUIT;
	}
	return AUX_LV_APP_EVENT_NONE;
}
