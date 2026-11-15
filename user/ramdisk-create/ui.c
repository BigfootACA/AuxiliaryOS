/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ramdisk-create-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static void ramdisk_create_status(
	ramdisk_create_ui*ui,const char*text,bool error
){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text);
	lv_obj_set_style_text_color(ui->status,
		error?aux_m3_scheme_current()->error:aux_m3_scheme_current()->on_surface,0);
}

int ramdisk_create_ui_collect(
	ramdisk_create_ui*ui,ramdisk_create_config*config,
	char*error,size_t length
){
	char size[64];
	ramdisk_create_config_init(config);
	if(ramdisk_create_set_output(config,lv_textarea_get_text(ui->output),
	   error,length)<0)return -1;
	strlcpy(size,lv_textarea_get_text(ui->size),sizeof(size));
	if(ramdisk_create_set_size(config,size,error,length)<0)return -1;
	config->use_image=lv_obj_has_state(ui->use_image,LV_STATE_CHECKED);
	if(ramdisk_create_set_path(config,config->use_image?
	   lv_textarea_get_text(ui->image):"",error,length)<0)return -1;
	return ramdisk_create_validate(config,error,length);
}

static void ramdisk_create_clicked(lv_event_t*event){
	ramdisk_create_ui*ui=lv_event_get_user_data(event);
	char error[RAMDISK_CREATE_ERROR_MAX]="";
	ramdisk_create_config config;
	if(ramdisk_create_ui_collect(ui,&config,error,sizeof(error))<0||
	   ramdisk_create_image(&config,error,sizeof(error))<0){
		ramdisk_create_status(ui,error,true);
		return;
	}
	ramdisk_create_status(ui,_("Ramdisk created; select it in Boot Linux"),false);
}

static void ramdisk_create_image_changed(lv_event_t*event){
	ramdisk_create_ui*ui=lv_event_get_user_data(event);
	bool use=lv_obj_has_state(ui->use_image,LV_STATE_CHECKED);
	lv_obj_set_style_opa(ui->image,use?LV_OPA_COVER:LV_OPA_50,0);
}

void ramdisk_create_ui_init(ramdisk_create_ui*ui){
	if(!ui)return;
	memset(ui,0,sizeof(*ui));
	ramdisk_create_config_init(&ui->config);
}

void ramdisk_create_ui_build(lv_obj_t*screen,void*opaque){
	ramdisk_create_ui*ui=opaque;
	lv_obj_t*bar,*page,*field,*button,*use_image;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,ui->title);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_OK,_("Create ramdisk"));
	lv_obj_add_event_cb(button,ramdisk_create_clicked,LV_EVENT_CLICKED,ui);
	ui->status=aux_m3_text(screen,AUX_M3_TEXT_LABEL,"");
	lv_obj_set_width(ui->status,LV_PCT(100));
	lv_obj_set_style_pad_hor(ui->status,aux_m3_dp(16),0);
	lv_obj_set_style_pad_ver(ui->status,aux_m3_dp(4),0);
	page=aux_m3_page(screen);
	lv_obj_set_flex_grow(page,1);
	field=aux_m3_text_field(page,_("Image"),"/boot/ramdisk.img");
	ui->image=aux_m3_text_field_input(field);
	lv_obj_set_width(ui->image,LV_PCT(100));
	if(ui->initial_image)lv_textarea_set_text(ui->image,ui->initial_image);
	(void)aux_lv_set_accessible_name(ui->image,_("Image"));
	use_image=ui->use_image=aux_m3_chip(page,NULL,_("Use image"),true);
	lv_obj_add_event_cb(ui->use_image,ramdisk_create_image_changed,
		LV_EVENT_VALUE_CHANGED,ui);
	if(ui->initial_image)lv_obj_add_state(use_image,LV_STATE_CHECKED);
	lv_obj_set_style_opa(ui->image,ui->initial_image?
		LV_OPA_COVER:LV_OPA_50,0);
	field=aux_m3_text_field(page,_("Ramdisk file"),"/boot/ramdisk");
	ui->output=aux_m3_text_field_input(field);
	lv_obj_set_width(ui->output,LV_PCT(100));
	lv_textarea_set_text(ui->output,"/boot/ramdisk");
	(void)aux_lv_set_accessible_name(ui->output,_("Ramdisk file"));
	field=aux_m3_text_field(page,_("Size"),NULL);
	ui->size=aux_m3_text_field_input(field);
	lv_obj_set_width(ui->size,LV_PCT(100));
	lv_textarea_set_text(ui->size,"16777216");
	(void)aux_lv_set_accessible_name(ui->size,_("Size"));
}

int ramdisk_create_ui_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
	   event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
	   event->input.input_value==1)return AUX_LV_APP_EVENT_QUIT;
	return AUX_LV_APP_EVENT_NONE;
}
