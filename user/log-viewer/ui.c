/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define LOG_VIEWER_TIME_WIDTH_DP 112
#define LOG_VIEWER_FONT_PX 13U

static const char*const log_viewer_filter_names[LOG_VIEWER_FILTER_COUNT]={"All","Warnings","Errors"};

/* A line takes its level's colour: errors the error colour, warnings amber, chatter muted. */
static lv_color_t log_viewer_level_color(log_viewer_level level){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	if(level>=LOG_VIEWER_LEVEL_ERROR)return scheme->error;
	if(level==LOG_VIEWER_LEVEL_WARNING)return lv_palette_main(LV_PALETTE_AMBER);
	if(level==LOG_VIEWER_LEVEL_NOTICE)return scheme->primary;
	if(level&&level<=LOG_VIEWER_LEVEL_DEBUG)return scheme->on_surface_variant;
	return scheme->on_surface;
}

static void log_viewer_table_draw(lv_event_t*event){
	log_viewer_ui*ui=lv_event_get_user_data(event);
	lv_draw_task_t*task=lv_event_get_draw_task(event);
	lv_draw_dsc_base_t*base=lv_draw_task_get_draw_dsc(task);
	lv_draw_label_dsc_t*label;
	if(!base||base->part!=LV_PART_ITEMS||base->id1>=ui->row_count)return;
	if(!(label=lv_draw_task_get_label_dsc(task)))return;
	if(base->id2==0)label->color=aux_m3_scheme_current()->on_surface_variant;
	else label->color=log_viewer_level_color(ui->model.lines[ui->rows[base->id1]].level);
}

/* Time takes a fixed column and the message the rest. */
static void log_viewer_columns(lv_obj_t*table){
	int32_t time=aux_m3_dp(LOG_VIEWER_TIME_WIDTH_DP),width=lv_obj_get_content_width(table);
	lv_table_set_column_width(table,0,time);
	lv_table_set_column_width(table,1,width>time?width-time:time);
}

static void log_viewer_table_resized(lv_event_t*event){
	log_viewer_columns(lv_event_get_target(event));
}

/* The rows the filter keeps, newest last and in view. */
static int log_viewer_show(log_viewer_ui*ui){
	const log_viewer_model*model=&ui->model;
	size_t shown=0;
	if(model->count>ui->row_capacity){
		size_t*rows=realloc(ui->rows,model->count*sizeof(*rows));
		if(!rows)return -1;
		ui->rows=rows,ui->row_capacity=model->count;
	}
	for(size_t index=0;index<model->count;index++)
		if(log_viewer_line_shown(&model->lines[index],ui->filter))ui->rows[shown++]=index;
	ui->row_count=shown;
	if(!ui->table)return 0;
	lv_table_set_row_count(ui->table,(uint32_t)shown);
	for(size_t row=0;row<shown;row++){
		const log_viewer_line*line=&model->lines[ui->rows[row]];
		lv_table_set_cell_value(ui->table,(uint32_t)row,0,line->time);
		lv_table_set_cell_value(ui->table,(uint32_t)row,1,line->message);
	}
	snprintf(ui->summary,sizeof(ui->summary),gui_i18n_tr("%zu of %zu lines"),shown,model->count);
	if(ui->status)lv_label_set_text(ui->status,ui->summary);
	lv_obj_update_layout(ui->table);
	lv_obj_scroll_to_y(ui->table,LV_COORD_MAX,LV_ANIM_OFF);
	return 0;
}

int log_viewer_ui_reload(log_viewer_ui*ui){
	if(log_viewer_model_load(&ui->model,ui->path)<0){
		if(ui->status){
			snprintf(ui->summary,sizeof(ui->summary),"%s: %s",ui->path,strerror(errno));
			lv_label_set_text(ui->status,ui->summary);
		}
		return -1;
	}
	return log_viewer_show(ui);
}

void log_viewer_ui_set_filter(log_viewer_ui*ui,log_viewer_filter filter){
	if(filter>=LOG_VIEWER_FILTER_COUNT)return;
	ui->filter=filter;
	for(unsigned index=0;index<LOG_VIEWER_FILTER_COUNT;index++)if(ui->chips[index]){
		if(index==filter)lv_obj_add_state(ui->chips[index],LV_STATE_CHECKED);
		else lv_obj_remove_state(ui->chips[index],LV_STATE_CHECKED);
	}
	(void)log_viewer_show(ui);
}

static void log_viewer_reload_clicked(lv_event_t*event){
	(void)log_viewer_ui_reload(lv_event_get_user_data(event));
}

static void log_viewer_end_clicked(lv_event_t*event){
	log_viewer_ui*ui=lv_event_get_user_data(event);
	if(ui->table)lv_obj_scroll_to_y(ui->table,LV_COORD_MAX,LV_ANIM_ON);
}

static void log_viewer_chip_clicked(lv_event_t*event){
	log_viewer_ui*ui=lv_event_get_user_data(event);
	lv_obj_t*chip=lv_event_get_target(event);
	for(unsigned index=0;index<LOG_VIEWER_FILTER_COUNT;index++)
		if(ui->chips[index]==chip)log_viewer_ui_set_filter(ui,(log_viewer_filter)index);
}

void log_viewer_ui_init(log_viewer_ui*ui,const char*path){
	memset(ui,0,sizeof(*ui));
	ui->path=path?path:LOG_VIEWER_DEFAULT_PATH;
}

void log_viewer_ui_destroy(log_viewer_ui*ui){
	log_viewer_model_clear(&ui->model);
	free(ui->rows);
	ui->rows=NULL,ui->row_count=ui->row_capacity=0;
}

/* Reload and jump to the end in the bar, the level filter under it, then the log. */
void log_viewer_ui_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	log_viewer_ui*ui=opaque;
	lv_obj_t*bar,*button,*row;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,gui_i18n_tr("Log Viewer"));
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_DOWN,NULL);
	(void)aux_lv_set_accessible_name(button,gui_i18n_tr("Newest"));
	lv_obj_add_event_cb(button,log_viewer_end_clicked,LV_EVENT_CLICKED,ui);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	(void)aux_lv_set_accessible_name(button,gui_i18n_tr("Refresh"));
	lv_obj_add_event_cb(button,log_viewer_reload_clicked,LV_EVENT_CLICKED,ui);
	row=lv_obj_create(screen);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_pad_hor(row,aux_m3_dp(16),0);
	lv_obj_set_style_pad_ver(row,aux_m3_dp(8),0);
	lv_obj_set_style_pad_column(row,aux_m3_dp(8),0);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	for(unsigned index=0;index<LOG_VIEWER_FILTER_COUNT;index++){
		ui->chips[index]=aux_m3_chip(row,NULL,gui_i18n_tr(log_viewer_filter_names[index]),true);
		lv_obj_add_event_cb(ui->chips[index],log_viewer_chip_clicked,LV_EVENT_CLICKED,ui);
	}
	ui->status=aux_m3_text(row,AUX_M3_TEXT_LABEL,"");
	aux_m3_text_set_variant(ui->status);
	lv_obj_set_flex_grow(ui->status,1);
	lv_obj_set_style_text_align(ui->status,LV_TEXT_ALIGN_RIGHT,0);
	ui->table=lv_table_create(screen);
	lv_obj_set_width(ui->table,LV_PCT(100));
	lv_obj_set_flex_grow(ui->table,1);
	lv_table_set_column_count(ui->table,2);
	lv_obj_set_style_bg_color(ui->table,scheme->surface_container_lowest,0);
	lv_obj_set_style_bg_opa(ui->table,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(ui->table,0,0);
	lv_obj_set_style_radius(ui->table,0,0);
	lv_obj_set_style_bg_opa(ui->table,LV_OPA_TRANSP,LV_PART_ITEMS);
	lv_obj_set_style_border_width(ui->table,0,LV_PART_ITEMS);
	lv_obj_set_style_pad_ver(ui->table,aux_m3_dp(2),LV_PART_ITEMS);
	lv_obj_set_style_text_font(ui->table,aux_lv_font_mono_px(LOG_VIEWER_FONT_PX),LV_PART_ITEMS);
	lv_obj_add_flag(ui->table,LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
	lv_obj_add_event_cb(ui->table,log_viewer_table_draw,LV_EVENT_DRAW_TASK_ADDED,ui);
	lv_obj_add_event_cb(ui->table,log_viewer_table_resized,LV_EVENT_SIZE_CHANGED,NULL);
	lv_obj_update_layout(screen);
	log_viewer_columns(ui->table);
	log_viewer_ui_set_filter(ui,ui->filter);
	(void)log_viewer_ui_reload(ui);
}

/* Escape closes the window, as in the other tools. */
int log_viewer_ui_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_type==EV_KEY&&
		event->input.input_code==KEY_ESC&&event->input.input_value==1)return AUX_LV_APP_EVENT_QUIT;
	return AUX_LV_APP_EVENT_NONE;
}
