/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<string.h>

/* Result sizes at SHELL_PREFS_DPI_DEFAULT, largest first; the first that fits is used. */
static const uint32_t calculator_result_sizes[]={56,44,34,26};

/* The key faces: the model's ASCII labels as the symbols people know. */
static const char*calculator_face(calculator_action action,const char*label){
	switch(action){
	case CALCULATOR_ACTION_MULTIPLY:return "\xC3\x97";
	case CALCULATOR_ACTION_DIVIDE:return "\xC3\xB7";
	case CALCULATOR_ACTION_BACKSPACE:return LV_SYMBOL_BACKSPACE;
	case CALCULATOR_ACTION_SIGN_TOGGLE:return "\xC2\xB1";
	default:return label;
	}
}

/* The model's ASCII operators shown as the signs on the keys. */
static void calculator_pretty(const char*source,char*text,size_t size){
	size_t used=0;
	for(;*source&&used+3U<size;source++){
		if(*source=='*')memcpy(text+used,"\xC3\x97",2),used+=2;
		else if(*source=='/')memcpy(text+used,"\xC3\xB7",2),used+=2;
		else text[used++]=*source;
	}
	text[used]=0;
}

/* The readout follows the model: the expression above, the value as large as fits. */
void calculator_ui_sync(calculator_ui*ui){
	const calculator_model*model=&ui->model;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	int32_t width=lv_obj_get_content_width(lv_obj_get_parent(ui->result));
	const lv_font_t*font=NULL;
	char value[CALCULATOR_DISPLAY_CAPACITY*2U],history[256];
	ui->sync_pending=false;
	if(model->error!=CALCULATOR_ERROR_NONE)snprintf(value,sizeof(value),"%s",calculator_error_text(model->error));
	else calculator_pretty(model->display[0]?model->display:"0",value,sizeof(value));
	for(size_t index=0;index<sizeof(calculator_result_sizes)/sizeof(calculator_result_sizes[0]);index++){
		font=aux_lv_font_px(calculator_result_sizes[index]);
		if(lv_text_get_width(value,(uint32_t)strlen(value),font,0)<=width)break;
	}
	lv_obj_set_style_text_font(ui->result,font,0);
	lv_obj_set_style_text_color(
		ui->result,model->error!=CALCULATOR_ERROR_NONE?scheme->error:scheme->on_surface,0
	);
	lv_label_set_text(ui->result,value);
	/* A long expression keeps its end, the part just typed. */
	{
		const char*expression=calculator_model_history(model);
		size_t length=strlen(expression);
		calculator_pretty(length>120U?expression+length-120U:expression,history,sizeof(history));
	}
	lv_label_set_text(ui->history,history);
}

static void calculator_ui_sync_async(void*opaque){
	calculator_ui_sync(opaque);
}

static void calculator_schedule(calculator_ui*ui){
	if(ui->sync_pending)return;
	ui->sync_pending=true;
	lv_async_call(calculator_ui_sync_async,ui);
}

static void calculator_key_clicked(lv_event_t*event){
	calculator_ui*ui=lv_event_get_user_data(event);
	lv_obj_t*key=lv_event_get_current_target(event);
	size_t index=(size_t)lv_obj_get_index(key);
	if(index>=CALCULATOR_BUTTON_COUNT)return;
	(void)calculator_model_apply(&ui->model,calculator_buttons[index].action);
	calculator_schedule(ui);
}

/* Digits are plain, operators secondary, the clearing keys tertiary and equals filled. */
static void calculator_key_colors(lv_obj_t*key,calculator_action action){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_color_t fill=scheme->surface_container_high,text=scheme->on_surface;
	if(action>=CALCULATOR_ACTION_ADD&&action<=CALCULATOR_ACTION_DIVIDE)
		fill=scheme->secondary_container,text=scheme->on_secondary_container;
	else if(action>=CALCULATOR_ACTION_CLEAR)
		fill=scheme->tertiary_container,text=scheme->on_tertiary_container;
	else if(action==CALCULATOR_ACTION_LEFT_PAREN||action==CALCULATOR_ACTION_RIGHT_PAREN)
		fill=scheme->secondary_container,text=scheme->on_secondary_container;
	if(action==CALCULATOR_ACTION_EQUALS)fill=scheme->primary,text=scheme->on_primary;
	lv_obj_set_style_bg_color(key,fill,0);
	lv_obj_set_style_text_color(key,text,0);
}

void calculator_ui_init(calculator_ui*ui){
	memset(ui,0,sizeof(*ui));
	calculator_model_init(&ui->model);
	calculator_keyboard_reset(&ui->keyboard);
}

void calculator_ui_destroy(calculator_ui*ui){
	if(ui->sync_pending)(void)lv_async_call_cancel(calculator_ui_sync_async,ui);
	calculator_model_destroy(&ui->model);
	ui->history=ui->result=NULL;
	ui->sync_pending=false;
}

void calculator_ui_build(lv_obj_t*screen,void*opaque){
	static int32_t columns[CALCULATOR_BUTTON_COLUMNS+1U];
	static int32_t rows[CALCULATOR_BUTTON_ROWS+1U];
	calculator_ui*ui=opaque;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*readout,*grid;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(screen,aux_m3_dp(12),0);
	lv_obj_set_style_pad_row(screen,aux_m3_dp(12),0);

	readout=lv_obj_create(screen);
	lv_obj_set_width(readout,LV_PCT(100));
	lv_obj_set_flex_grow(readout,2);
	lv_obj_set_style_bg_color(readout,scheme->surface_container_low,0);
	lv_obj_set_style_bg_opa(readout,LV_OPA_COVER,0);
	lv_obj_set_style_radius(readout,aux_m3_dp(24),0);
	lv_obj_set_style_pad_hor(readout,aux_m3_dp(20),0);
	lv_obj_set_style_pad_ver(readout,aux_m3_dp(12),0);
	lv_obj_set_flex_flow(readout,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(readout,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
	lv_obj_remove_flag(readout,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(readout,LV_OBJ_FLAG_CLICKABLE);
	ui->history=aux_m3_text(readout,AUX_M3_TEXT_TITLE,"");
	aux_m3_text_set_variant(ui->history);
	lv_obj_set_width(ui->history,LV_PCT(100));
	lv_obj_set_style_text_align(ui->history,LV_TEXT_ALIGN_RIGHT,0);
	lv_label_set_long_mode(ui->history,LV_LABEL_LONG_DOT);
	ui->result=lv_label_create(readout);
	lv_obj_set_width(ui->result,LV_PCT(100));
	lv_obj_set_style_text_align(ui->result,LV_TEXT_ALIGN_RIGHT,0);
	lv_label_set_long_mode(ui->result,LV_LABEL_LONG_DOT);

	for(unsigned index=0;index<CALCULATOR_BUTTON_COLUMNS;index++)columns[index]=LV_GRID_FR(1);
	columns[CALCULATOR_BUTTON_COLUMNS]=LV_GRID_TEMPLATE_LAST;
	for(unsigned index=0;index<CALCULATOR_BUTTON_ROWS;index++)rows[index]=LV_GRID_FR(1);
	rows[CALCULATOR_BUTTON_ROWS]=LV_GRID_TEMPLATE_LAST;
	grid=lv_obj_create(screen);
	lv_obj_set_width(grid,LV_PCT(100));
	lv_obj_set_flex_grow(grid,5);
	lv_obj_set_style_pad_gap(grid,aux_m3_dp(10),0);
	lv_obj_set_grid_dsc_array(grid,columns,rows);
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_CLICKABLE);
	for(size_t index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		const calculator_button_definition*button=&calculator_buttons[index];
		lv_obj_t*key=aux_m3_button(
			grid,AUX_M3_BUTTON_TONAL,NULL,calculator_face(button->action,button->label)
		);
		aux_m3_text_set_role(aux_m3_button_label(key),AUX_M3_TEXT_HEADLINE);
		calculator_key_colors(key,button->action);
		lv_obj_set_style_pad_all(key,0,0);
		lv_obj_remove_flag(key, LV_OBJ_FLAG_SCROLL_CHAIN);
		lv_obj_set_ext_click_area(key, aux_m3_dp(4));
		lv_obj_set_grid_cell(
			key,LV_GRID_ALIGN_STRETCH,(int32_t)(index%CALCULATOR_BUTTON_COLUMNS),1,
			LV_GRID_ALIGN_STRETCH,(int32_t)(index/CALCULATOR_BUTTON_COLUMNS),1
		);
		/* A sign on a key is read as what it does. */
		(void)aux_lv_set_accessible_name(key,button->accessible_name);
		lv_obj_add_event_cb(key,calculator_key_clicked,LV_EVENT_CLICKED,ui);
		/* Typing is the window's; the keys only take taps. */
		lv_group_remove_obj(key);
	}
	lv_obj_update_layout(screen);
	calculator_ui_sync(ui);
}

int calculator_ui_event(const struct window_event*event,void*opaque){
	calculator_ui*ui=opaque;
	calculator_action action;
	int result;
	if(!event)return AUX_LV_APP_EVENT_NONE;
	if(event->flags&WINDOW_EVENT_OVERFLOW)
		calculator_keyboard_reset(&ui->keyboard);
	if(event->type==WINDOW_EVENT_DESTROYED)return AUX_LV_APP_EVENT_QUIT;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		calculator_keyboard_reset(&ui->keyboard);
		return AUX_LV_APP_EVENT_NONE;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return AUX_LV_APP_EVENT_NONE;
	result=calculator_keyboard_translate(
		&ui->keyboard,event->input.input_code,
		event->input.input_value,&action
	);
	if(result<0)return -1;
	if(result==CALCULATOR_KEY_QUIT)return AUX_LV_APP_EVENT_QUIT;
	if(result!=CALCULATOR_KEY_ACTION)return AUX_LV_APP_EVENT_NONE;
	if(calculator_model_apply(&ui->model,action)<0)return -1;
	calculator_schedule(ui);
	return AUX_LV_APP_EVENT_NONE;
}
