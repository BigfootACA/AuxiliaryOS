/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdio.h>
#include<string.h>

#define SYSMON_ICON_SEARCH "\xEF\x80\x82"

/* Samples the CPU chart keeps: a minute at the default interval. */
#define SYSMON_HISTORY_POINTS 60U
#define SYSMON_COLUMN_COUNT 5U
#define SYSMON_CARD_COUNT 4U
/* The chart, bar or detail under each card's value; kept compact and hidden while scrolled. */
#define SYSMON_CARD_EXTRA_HEIGHT 18
/* How far the table scrolls before the cards fold away. */
#define SYSMON_COLLAPSE_SCROLL 20
#define SYSMON_TABLE_FONT_DEFAULT_PX 13U
#define SYSMON_TABLE_FONT_MIN_PX 9U
#define SYSMON_TABLE_FONT_MAX_PX 22U

typedef enum sysmon_column{
	SYSMON_COLUMN_NAME,
	SYSMON_COLUMN_PID,
	SYSMON_COLUMN_CPU,
	SYSMON_COLUMN_MEMORY,
	SYSMON_COLUMN_STATE,
}sysmon_column;

typedef struct sysmon_ctx{
	system_monitor_model model;
	lv_obj_t*screen;
	lv_obj_t*pause;
	lv_obj_t*cpu_value;
	lv_obj_t*cpu_chart;
	lv_chart_series_t*cpu_series;
	lv_obj_t*memory_value;
	lv_obj_t*memory_bar;
	lv_obj_t*memory_detail;
	lv_obj_t*load_value;
	lv_obj_t*uptime;
	lv_obj_t*process_value;
	lv_obj_t*process_detail;
	lv_obj_t*filter;
	lv_obj_t*header;
	lv_obj_t*table;
	lv_obj_t*details;
	lv_obj_t*details_text;
	lv_obj_t*snackbar;
	aux_lv_dialog*dialog;
	lv_obj_t*card_extras[SYSMON_CARD_COUNT];
	unsigned card_count;
	bool cards_collapsed;
	system_monitor_confirmation dialog_kind;
	/* What the drawn rows and chart last showed. */
	uint64_t drawn_generation;
	size_t drawn_rows;
	size_t drawn_selected;
	char drawn_error[SYSTEM_MONITOR_ERROR_MAX];
	uint8_t history[SYSMON_HISTORY_POINTS];
	unsigned history_count;
	bool sync_pending;
	bool chart_pending;
	bool chart_flush_pending;
	bool follow_selection;
	bool shift;
	uint32_t table_font_px;
	int32_t pinch_ids[2];
	int32_t pinch_x[2];
	int32_t pinch_y[2];
	uint8_t pinch_count;
	uint32_t pinch_start_dist;
	uint32_t pinch_start_font;
}sysmon_ctx;

static sysmon_ctx sysmon_main;
static lv_timer_t*sysmon_ticker;

static void sysmon_sync(void*unused);

/*
 * The readings on screen are live, so the timer runs until the next sample is
 * due and not at all when sampling is paused. A hidden window runs no timers.
 */
static void sysmon_arm(void){
	system_monitor_model*model=&sysmon_main.model;
	uint64_t now,left;
	if(!sysmon_ticker)return;
	if(model->paused){
		lv_timer_pause(sysmon_ticker);
		return;
	}
	left=system_monitor_model_now(model,&now)==0&&model->next_refresh_ms>now?
		model->next_refresh_ms-now:1U;
	lv_timer_set_period(sysmon_ticker,left>UINT32_MAX/2U?UINT32_MAX/2U:(uint32_t)left);
	lv_timer_reset(sysmon_ticker);
	lv_timer_resume(sysmon_ticker);
}

system_monitor_model*sysmon_model(void){
	return &sysmon_main.model;
}

/* Model changes are drawn on the next timer pass, outside the event that made them. */
static void sysmon_schedule(void){
	if(sysmon_main.sync_pending)return;
	sysmon_main.sync_pending=true;
	lv_async_call(sysmon_sync,NULL);
}

static void sysmon_set_text(lv_obj_t*label,const char*text){
	if(label&&strcmp(lv_label_get_text(label),text))lv_label_set_text(label,text);
}

static void sysmon_size_text(uint64_t kib,char*text,size_t length){
	static const char*const units[]={"MB","GB","TB"};
	uint64_t tenths=kib*10U/1024U;
	unsigned unit=0;
	if(kib<1024U){
		snprintf(text,length,"%llu KB",(unsigned long long)kib);
		return;
	}
	while(tenths>=10240U&&unit+1U<sizeof(units)/sizeof(units[0]))tenths/=1024U,unit++;
	snprintf(
		text,length,"%llu.%llu %s",(unsigned long long)(tenths/10U),
		(unsigned long long)(tenths%10U),units[unit]
	);
}

static void sysmon_percent_text(uint32_t basis_points,char*text,size_t length){
	snprintf(text,length,"%u.%u%%",basis_points/100U,(basis_points%100U)/10U);
}

static void sysmon_pause_clicked(lv_event_t*event){
	(void)event;
	(void)system_monitor_model_toggle_pause(&sysmon_main.model);
	sysmon_main.chart_flush_pending=true;
	sysmon_schedule();
}

static void sysmon_refresh_clicked(lv_event_t*event){
	(void)event;
	(void)system_monitor_model_refresh(&sysmon_main.model,true);
	sysmon_main.chart_flush_pending=true;
	sysmon_schedule();
}

static void sysmon_filter_changed(lv_event_t*event){
	(void)event;
	(void)system_monitor_model_set_filter(&sysmon_main.model,lv_textarea_get_text(sysmon_main.filter));
	sysmon_schedule();
}

static void sysmon_signal_clicked(lv_event_t*event){
	(void)system_monitor_model_request_signal(
		&sysmon_main.model,(system_monitor_confirmation)(uintptr_t)lv_event_get_user_data(event)
	);
	sysmon_schedule();
}

static void sysmon_dialog_cancel(lv_event_t*event){
	(void)event;
	(void)system_monitor_model_cancel_signal(&sysmon_main.model);
	sysmon_schedule();
}

static void sysmon_dialog_confirm(lv_event_t*event){
	(void)event;
	if(system_monitor_model_confirm_signal(&sysmon_main.model)<0&&!sysmon_main.model.error[0])
		snprintf(sysmon_main.model.error,sizeof(sysmon_main.model.error),"signal: %s",strerror(errno));
	(void)system_monitor_model_refresh(&sysmon_main.model,true);
	sysmon_schedule();
}

static void sysmon_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	(void)opaque,(void)text;
	/* The dialog is freed by the time it reports its answer. */
	sysmon_main.dialog=NULL;
	if(response==AUX_LV_DIALOG_CANCEL)sysmon_dialog_cancel(NULL);
	else if(response==AUX_LV_DIALOG_ACCEPT)sysmon_dialog_confirm(NULL);
}

static void sysmon_dismiss_error(lv_event_t*event){
	(void)event;
	sysmon_main.model.error[0]=0;
	sysmon_schedule();
}

static void sysmon_row_clicked(lv_event_t*event){
	uint32_t row,column;
	(void)event;
	lv_table_get_selected_cell(sysmon_main.table,&row,&column);
	if(row==LV_TABLE_CELL_NONE)return;
	(void)system_monitor_model_select(&sysmon_main.model,row);
	sysmon_schedule();
}

static void sysmon_header_clicked(lv_event_t*event){
	static const system_monitor_sort sorts[SYSMON_COLUMN_COUNT]={
		[SYSMON_COLUMN_NAME]=SYSTEM_MONITOR_SORT_NAME,
		[SYSMON_COLUMN_PID]=SYSTEM_MONITOR_SORT_PID,
		[SYSMON_COLUMN_CPU]=SYSTEM_MONITOR_SORT_CPU,
		[SYSMON_COLUMN_MEMORY]=SYSTEM_MONITOR_SORT_MEMORY,
		[SYSMON_COLUMN_STATE]=SYSTEM_MONITOR_SORT_CPU,
	};
	uint32_t row,column;
	(void)event;
	lv_table_get_selected_cell(sysmon_main.header,&row,&column);
	if(column>=SYSMON_COLUMN_COUNT||column==SYSMON_COLUMN_STATE)return;
	(void)system_monitor_model_set_sort(&sysmon_main.model,sorts[column]);
	sysmon_schedule();
}

/*
 * Cells of a table share one style; per row and column looks are set as each
 * cell is drawn: numbers align right, the chosen row is filled.
 */
static void sysmon_table_draw(lv_event_t*event){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_draw_task_t*task=lv_event_get_draw_task(event);
	lv_draw_dsc_base_t*base=lv_draw_task_get_draw_dsc(task);
	bool header=lv_event_get_user_data(event)!=NULL;
	bool selected;
	lv_draw_label_dsc_t*label;
	lv_draw_fill_dsc_t*fill;
	if(!base||base->part!=LV_PART_ITEMS)return;
	selected=!header&&base->id1==sysmon_main.model.selected_view;
	if((label=lv_draw_task_get_label_dsc(task))){
		if(base->id2>=SYSMON_COLUMN_PID&&base->id2<=SYSMON_COLUMN_MEMORY)label->align=LV_TEXT_ALIGN_RIGHT;
		if(header)label->color=scheme->on_surface_variant;
		else if(selected)label->color=scheme->on_secondary_container;
	}
	if(selected&&(fill=lv_draw_task_get_fill_dsc(task))){
		fill->color=scheme->secondary_container;
		fill->opa=LV_OPA_COVER;
	}
}

/* Name takes what the fixed columns leave; hide State on narrow portrait screens. */
static void sysmon_columns(lv_obj_t*table){
	static const int32_t wide[SYSMON_COLUMN_COUNT] = { 0, 80, 104, 112, 80 };
	static const int32_t compact[SYSMON_COLUMN_COUNT] = { 0, 52, 74, 86, 0 };
	int32_t fixed=0,width=lv_obj_get_content_width(table);
	const int32_t*widths=width>0&&width<aux_m3_dp(520)?compact:wide;
	uint32_t cols=widths==compact?SYSMON_COLUMN_COUNT-1U:SYSMON_COLUMN_COUNT;
	uint32_t prev=lv_table_get_column_count(table);
	if(widths==compact)lv_obj_set_style_pad_hor(table,aux_m3_dp(6),LV_PART_ITEMS);
	else lv_obj_remove_local_style_prop(table,LV_STYLE_PAD_LEFT,LV_PART_ITEMS),
		lv_obj_remove_local_style_prop(table,LV_STYLE_PAD_RIGHT,LV_PART_ITEMS);
	if(prev!=cols)lv_table_set_column_count(table,cols);
	for(uint32_t column=1;column<cols;column++){
		lv_table_set_column_width(table,column,aux_m3_dp(widths[column]));
		fixed+=aux_m3_dp(widths[column]);
	}
	lv_table_set_column_width(table,SYSMON_COLUMN_NAME,
		width>fixed+aux_m3_dp(96)?width-fixed:aux_m3_dp(96));
	if(prev!=cols&&sysmon_main.screen)sysmon_schedule();
}

static void sysmon_table_resized(lv_event_t*event){
	sysmon_columns(lv_event_get_target(event));
}

static lv_obj_t*sysmon_table(lv_obj_t*parent,bool header){
	lv_obj_t*table=lv_table_create(parent);
	lv_table_set_column_count(table,SYSMON_COLUMN_COUNT);
	lv_obj_set_width(table,LV_PCT(100));
	lv_obj_add_flag(table,LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
	lv_obj_add_event_cb(table,sysmon_table_draw,LV_EVENT_DRAW_TASK_ADDED,header?(void*)1:NULL);
	lv_obj_add_event_cb(table,sysmon_table_resized,LV_EVENT_SIZE_CHANGED,NULL);
	lv_obj_add_event_cb(
		table,header?sysmon_header_clicked:sysmon_row_clicked,LV_EVENT_VALUE_CHANGED,NULL
	);
	/* A cell at or below LV_OPA_MIN draws no fill to recolour; give each a trace of one. */
	lv_obj_set_style_bg_opa(table,LV_OPA_MIN+1,LV_PART_ITEMS);
	lv_obj_set_style_bg_color(table,aux_m3_scheme_current()->surface,LV_PART_ITEMS);
	lv_group_remove_obj(table);
	return table;
}

/*
 * Every card is the same: a title, a value line of the headline's height and
 * an extra strip of fixed height. They share the row's width equally, so the
 * cards line up and a changing value never reflows the window.
 */
static lv_obj_t *sysmon_card(lv_obj_t *parent, const char *title, lv_obj_t **value)
{
	lv_obj_t *card = aux_m3_card(parent, AUX_M3_CARD_FILLED), *extra;

	lv_obj_set_width(card, 0);
	lv_obj_set_flex_grow(card, 1);
	lv_obj_set_height(card, LV_SIZE_CONTENT);
	lv_obj_set_style_pad_hor(card, aux_m3_dp(10), 0);
	lv_obj_set_style_pad_ver(card, aux_m3_dp(6), 0);
	lv_obj_set_style_pad_row(card, aux_m3_dp(2), 0);
	aux_m3_text_set_variant(aux_m3_text(card, AUX_M3_TEXT_LABEL, title));
	*value = aux_m3_text(card, AUX_M3_TEXT_TITLE, "--");
	lv_obj_set_width(*value, LV_PCT(100));
	lv_obj_set_height(*value, lv_font_get_line_height(lv_obj_get_style_text_font(*value, 0)));
	lv_label_set_long_mode(*value, LV_LABEL_LONG_DOT);
	extra = lv_obj_create(card);
	lv_obj_set_size(extra, LV_PCT(100), aux_m3_dp(SYSMON_CARD_EXTRA_HEIGHT));
	lv_obj_set_style_bg_opa(extra, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(extra, 0, 0);
	lv_obj_set_style_pad_all(extra, 0, 0);
	lv_obj_set_style_pad_row(extra, aux_m3_dp(2), 0);
	lv_obj_set_flex_flow(extra, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(extra, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_remove_flag(extra, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(extra, LV_OBJ_FLAG_CLICKABLE);
	if (sysmon_main.card_count < SYSMON_CARD_COUNT)
		sysmon_main.card_extras[sysmon_main.card_count++] = extra;
	return extra;
}

static lv_obj_t*sysmon_detail(lv_obj_t*extra){
	lv_obj_t*label=aux_m3_text(extra,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(label);
	lv_obj_set_width(label,LV_PCT(100));
	lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	return label;
}

static void sysmon_set_collapsed(bool collapsed){
	if(collapsed==sysmon_main.cards_collapsed)return;
	sysmon_main.cards_collapsed=collapsed;
	for(unsigned index=0;index<sysmon_main.card_count;index++){
		if(collapsed)lv_obj_add_flag(sysmon_main.card_extras[index],LV_OBJ_FLAG_HIDDEN);
		else lv_obj_remove_flag(sysmon_main.card_extras[index],LV_OBJ_FLAG_HIDDEN);
	}
}

/*
 * Scrolling the processes folds the cards to their titles and values, which
 * gives the table their extra strips; back at the top they unfold. A table
 * that would fit once they fold is left alone, or the fold itself would scroll
 * it back to the top and unfold them again.
 */
static void sysmon_table_scrolled(lv_event_t*event){
	lv_obj_t*table=lv_event_get_target(event);
	int32_t top=lv_obj_get_scroll_y(table);
	int32_t range=top+lv_obj_get_scroll_bottom(table);
	int32_t freed=aux_m3_dp(SYSMON_CARD_EXTRA_HEIGHT+4);
	if(!sysmon_main.cards_collapsed&&top>aux_m3_dp(SYSMON_COLLAPSE_SCROLL)&&
		range>freed+aux_m3_dp(SYSMON_COLLAPSE_SCROLL))sysmon_set_collapsed(true);
	else if(sysmon_main.cards_collapsed&&top<=0)sysmon_set_collapsed(false);
}

static void sysmon_history_push(uint32_t basis_points){
	uint8_t percent=(uint8_t)(basis_points>10000U?100U:basis_points/100U);
	if(sysmon_main.history_count<SYSMON_HISTORY_POINTS)
		sysmon_main.history[sysmon_main.history_count++]=percent;
	else{
		memmove(sysmon_main.history,sysmon_main.history+1,SYSMON_HISTORY_POINTS-1U);
		sysmon_main.history[SYSMON_HISTORY_POINTS-1U]=percent;
	}
}

static void sysmon_draw_chart(void){
	unsigned offset=SYSMON_HISTORY_POINTS-sysmon_main.history_count;
	int32_t*points=lv_chart_get_y_array(sysmon_main.cpu_chart,sysmon_main.cpu_series);
	bool changed=false;
	for(unsigned index=0;index<SYSMON_HISTORY_POINTS;index++){
		int32_t value=index<offset?LV_CHART_POINT_NONE:sysmon_main.history[index-offset];
		if(points[index]==value)continue;
		points[index]=value,changed=true;
	}
	if(changed)sysmon_main.chart_pending=true;
	if(sysmon_main.chart_pending&&!sysmon_main.cards_collapsed&&
		(sysmon_main.chart_flush_pending||
			sysmon_main.model.refresh_generation<=1U||
			sysmon_main.model.refresh_generation%5U==0U)){
		lv_chart_refresh(sysmon_main.cpu_chart);
		sysmon_main.chart_pending=false;
		sysmon_main.chart_flush_pending=false;
	}
}

static void sysmon_draw_summary(void){
	const system_monitor_model*model=&sysmon_main.model;
	const system_monitor_snapshot*snapshot=&model->snapshot;
	uint64_t used=snapshot->memory_total_kib>snapshot->memory_available_kib?
		snapshot->memory_total_kib-snapshot->memory_available_kib:0;
	uint64_t seconds=snapshot->uptime_ms/1000U;
	char text[96],total[32];
	sysmon_percent_text(model->cpu_basis_points,text,sizeof(text));
	sysmon_set_text(sysmon_main.cpu_value,text);
	sysmon_size_text(used,text,sizeof(text));
	sysmon_set_text(sysmon_main.memory_value,text);
	sysmon_size_text(snapshot->memory_total_kib,total,sizeof(total));
	snprintf(
		text,sizeof(text),"%s %s, %u%%",_("of"),total,
		snapshot->memory_total_kib?(unsigned)(used*100U/snapshot->memory_total_kib):0U
	);
	sysmon_set_text(sysmon_main.memory_detail,text);
	lv_bar_set_value(
		sysmon_main.memory_bar,
		snapshot->memory_total_kib?(int32_t)(used*100U/snapshot->memory_total_kib):0,LV_ANIM_OFF
	);
	if(snapshot->load_valid)snprintf(
		text,sizeof(text),"%u.%02u  %u.%02u  %u.%02u",
		model->load_milli[0]/1000U,model->load_milli[0]%1000U/10U,
		model->load_milli[1]/1000U,model->load_milli[1]%1000U/10U,
		model->load_milli[2]/1000U,model->load_milli[2]%1000U/10U
	);
	else snprintf(text,sizeof(text),"--");
	sysmon_set_text(sysmon_main.load_value,text);
	snprintf(
		text,sizeof(text),"%s %llud %02llu:%02llu:%02llu",_("Up"),
		(unsigned long long)(seconds/86400U),(unsigned long long)(seconds/3600U%24U),
		(unsigned long long)(seconds/60U%60U),(unsigned long long)(seconds%60U)
	);
	sysmon_set_text(sysmon_main.uptime,text);
	snprintf(text,sizeof(text),"%zu",snapshot->process_count);
	sysmon_set_text(sysmon_main.process_value,text);
	snprintf(
		text,sizeof(text),"%u %s, %u CPU",snapshot->runnable,_("runnable"),snapshot->cpu_count
	);
	sysmon_set_text(sysmon_main.process_detail,text);
}

/* True when the cell's text changed. */
static bool sysmon_cell(uint32_t row,uint32_t column,const char*text){
	const char*current=row<lv_table_get_row_count(sysmon_main.table)?
		lv_table_get_cell_value(sysmon_main.table,row,column):NULL;
	if(current&&!strcmp(current,text))return false;
	lv_table_set_cell_value(sysmon_main.table,row,column,text);
	/* One line a row: a long name is cut, not wrapped into a taller row. */
	lv_table_add_cell_ctrl(sysmon_main.table,row,column,LV_TABLE_CELL_CTRL_TEXT_CROP);
	return true;
}

static int32_t sysmon_row_height(void);

/* Ask for the cells of one row from column first to last to be drawn again, and nothing more. */
static void sysmon_invalidate_cells(uint32_t row,uint32_t first,uint32_t last){
	lv_obj_t*table=sysmon_main.table;
	int32_t height=sysmon_row_height();
	lv_area_t area;
	lv_obj_get_coords(table,&area);
	area.x1+=lv_obj_get_style_pad_left(table,LV_PART_MAIN)-lv_obj_get_scroll_x(table);
	for(uint32_t column=0;column<first;column++)area.x1+=lv_table_get_column_width(table,column);
	area.x2=area.x1-1;
	for(uint32_t column=first;column<=last;column++)area.x2+=lv_table_get_column_width(table,column);
	area.y1+=lv_obj_get_style_pad_top(table,LV_PART_MAIN)+(int32_t)row*height-lv_obj_get_scroll_y(table);
	area.y2=area.y1+height-1;
	lv_obj_invalidate_area(table,&area);
}

static void sysmon_draw_header(void){
	static const char*const labels[SYSMON_COLUMN_COUNT]={N_("Name"),N_("PID"),N_("CPU"),N_("Memory"),N_("State")};
	static const sysmon_column active[]={
		[SYSTEM_MONITOR_SORT_CPU]=SYSMON_COLUMN_CPU,
		[SYSTEM_MONITOR_SORT_MEMORY]=SYSMON_COLUMN_MEMORY,
		[SYSTEM_MONITOR_SORT_PID]=SYSMON_COLUMN_PID,
		[SYSTEM_MONITOR_SORT_NAME]=SYSMON_COLUMN_NAME,
	};
	const system_monitor_model*model=&sysmon_main.model;
	uint32_t cols=lv_table_get_column_count(sysmon_main.header);
	char text[48];
	if(cols>SYSMON_COLUMN_COUNT)cols=SYSMON_COLUMN_COUNT;
	for(uint32_t column=0;column<cols;column++){
		if(column==active[model->sort])snprintf(
			text,sizeof(text),"%s %s",_(labels[column]),
			model->ascending?LV_SYMBOL_UP:LV_SYMBOL_DOWN
		);
		else snprintf(text,sizeof(text),"%s",_(labels[column]));
		if(strcmp(lv_table_get_cell_value(sysmon_main.header,0,column),text)){
			lv_table_set_cell_value(sysmon_main.header,0,column,text);
			lv_table_add_cell_ctrl(sysmon_main.header,0,column,LV_TABLE_CELL_CTRL_TEXT_CROP);
		}
	}
}

/*
 * A table invalidates the whole of itself for every cell it is given, so each
 * refresh redrew and presented every row for a few changed percentages. With
 * the row count unchanged, only the changed span of each row is redrawn.
 */
static void sysmon_draw_rows(void){
	const system_monitor_model*model=&sysmon_main.model;
	lv_obj_t*table=sysmon_main.table;
	lv_display_t*display=lv_obj_get_display(table);
	uint32_t rows=(uint32_t)(model->view_count?:1U);
	uint32_t cols=lv_table_get_column_count(table);
	bool partial=lv_display_is_invalidation_enabled(display);
	char text[48];
	if(cols>SYSMON_COLUMN_COUNT)cols=SYSMON_COLUMN_COUNT;
	if(lv_table_get_row_count(table)!=rows)lv_table_set_row_count(table,rows);
	if(!model->view_count){
		sysmon_cell(0,SYSMON_COLUMN_NAME,model->valid?_("No processes"):"...");
		for(uint32_t column=1;column<cols;column++)sysmon_cell(0,column,"");
		return;
	}
	if(partial)lv_display_enable_invalidation(display,false);
	for(size_t row=0;row<model->view_count;row++){
		const system_monitor_process*process=&model->snapshot.processes[model->view[row]];
		char state[2]={process->state?process->state:'?',0};
		uint32_t first=cols,last=0;
		bool changed[SYSMON_COLUMN_COUNT]={0};
		changed[SYSMON_COLUMN_NAME]=sysmon_cell((uint32_t)row,SYSMON_COLUMN_NAME,process->identity.name);
		snprintf(text,sizeof(text),"%d",(int)process->identity.pid);
		changed[SYSMON_COLUMN_PID]=sysmon_cell((uint32_t)row,SYSMON_COLUMN_PID,text);
		sysmon_percent_text(process->cpu_basis_points,text,sizeof(text));
		changed[SYSMON_COLUMN_CPU]=sysmon_cell((uint32_t)row,SYSMON_COLUMN_CPU,text);
		sysmon_size_text(process->rss_kib,text,sizeof(text));
		changed[SYSMON_COLUMN_MEMORY]=sysmon_cell((uint32_t)row,SYSMON_COLUMN_MEMORY,text);
		if(cols>SYSMON_COLUMN_STATE)
			changed[SYSMON_COLUMN_STATE]=sysmon_cell((uint32_t)row,SYSMON_COLUMN_STATE,state);
		if(!partial)continue;
		for(uint32_t column=0;column<cols;column++){
			if(!changed[column])continue;
			if(first==cols)first=column;
			last=column;
		}
		if(first==cols)continue;
		lv_display_enable_invalidation(display,true);
		sysmon_invalidate_cells((uint32_t)row,first,last);
		lv_display_enable_invalidation(display,false);
	}
	if(partial)lv_display_enable_invalidation(display,true);
}

/* The selected process and what can be done to it, under the table. */
static void sysmon_draw_details(void){
	const system_monitor_process*process=system_monitor_model_selected(&sysmon_main.model);
	const char*command;
	char text[SYSTEM_MONITOR_COMMAND_MAX+SYSTEM_MONITOR_NAME_MAX+32];
	if(!process){
		lv_obj_add_flag(sysmon_main.details,LV_OBJ_FLAG_HIDDEN);
		return;
	}
	/* Showing a shown bar still redraws all of it. */
	if(lv_obj_has_flag(sysmon_main.details,LV_OBJ_FLAG_HIDDEN))
		lv_obj_remove_flag(sysmon_main.details,LV_OBJ_FLAG_HIDDEN);
	command = system_monitor_model_selected_command(&sysmon_main.model);
	if (sysmon_main.screen &&
	    lv_obj_get_width(sysmon_main.screen) < aux_m3_dp(600))
		snprintf(text, sizeof(text), "%s (PID %d)",
			 process->identity.name, (int)process->identity.pid);
	else
		snprintf(text, sizeof(text), "%s (%d)  %s",
			 process->identity.name, (int)process->identity.pid,
			 command[0] ? command : "");
	sysmon_set_text(sysmon_main.details_text, text);
}

static void sysmon_draw_snackbar(void){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	const char*error=sysmon_main.model.error;
	lv_obj_t*text,*button;
	if(!strcmp(error,sysmon_main.drawn_error))return;
	snprintf(sysmon_main.drawn_error,sizeof(sysmon_main.drawn_error),"%s",error);
	if(sysmon_main.snackbar){
		lv_obj_delete(sysmon_main.snackbar);
		sysmon_main.snackbar=NULL;
	}
	if(!error[0])return;
	sysmon_main.snackbar=lv_obj_create(sysmon_main.screen);
	lv_obj_add_flag(sysmon_main.snackbar,LV_OBJ_FLAG_FLOATING);
	lv_obj_set_size(sysmon_main.snackbar,LV_PCT(90),LV_SIZE_CONTENT);
	lv_obj_set_style_max_width(sysmon_main.snackbar,aux_m3_dp(560),0);
	lv_obj_align(sysmon_main.snackbar,LV_ALIGN_BOTTOM_MID,0,-aux_m3_dp(72));
	lv_obj_set_style_bg_color(sysmon_main.snackbar,scheme->inverse_surface,0);
	lv_obj_set_style_bg_opa(sysmon_main.snackbar,LV_OPA_COVER,0);
	lv_obj_set_style_radius(sysmon_main.snackbar,aux_m3_dp(4),0);
	lv_obj_set_style_pad_hor(sysmon_main.snackbar,aux_m3_dp(16),0);
	lv_obj_set_style_pad_ver(sysmon_main.snackbar,aux_m3_dp(6),0);
	lv_obj_set_flex_flow(sysmon_main.snackbar,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(sysmon_main.snackbar,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(sysmon_main.snackbar,LV_OBJ_FLAG_SCROLLABLE);
	text=aux_m3_text(sysmon_main.snackbar,AUX_M3_TEXT_BODY_SMALL,error);
	lv_obj_set_style_text_color(text,scheme->inverse_on_surface,0);
	lv_obj_set_flex_grow(text,1);
	button=aux_m3_button(sysmon_main.snackbar,AUX_M3_BUTTON_ICON,LV_SYMBOL_CLOSE,NULL);
	lv_obj_set_style_text_color(button,scheme->inverse_on_surface,0);
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,sysmon_dismiss_error,LV_EVENT_CLICKED,NULL);
}

/* The signal question is the model's state; the dialog follows it. */
static void sysmon_draw_dialog(void){
	const system_monitor_model*model=&sysmon_main.model;
	const system_monitor_identity*identity=&model->confirmation_identity;
	char text[SYSTEM_MONITOR_NAME_MAX+32];
	if(model->confirmation==sysmon_main.dialog_kind)return;
	if(sysmon_main.dialog){
		aux_lv_dialog_close(sysmon_main.dialog);
		sysmon_main.dialog=NULL;
	}
	sysmon_main.dialog_kind=model->confirmation;
	if(model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE)return;
	snprintf(text,sizeof(text),"%s (%d)",identity->name,(int)identity->pid);
	sysmon_main.dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(sysmon_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CONFIRM,
			.title=model->confirmation==SYSTEM_MONITOR_CONFIRM_KILL?
				_("Kill"):_("Terminate"),
			.message=text,
			.cancel_label=_("Cancel"),
			.accept_label=model->confirmation==SYSTEM_MONITOR_CONFIRM_KILL?
				_("Kill"):_("Terminate"),
		},sysmon_dialog_done,NULL
	);
	if(!sysmon_main.dialog)return;
}

static int32_t sysmon_row_height(void){
	const lv_font_t*font=lv_obj_get_style_text_font(sysmon_main.table,LV_PART_ITEMS);
	return lv_font_get_line_height(font)+
		lv_obj_get_style_pad_top(sysmon_main.table,LV_PART_ITEMS)+
		lv_obj_get_style_pad_bottom(sysmon_main.table,LV_PART_ITEMS);
}

static void sysmon_sync(void*unused){
	system_monitor_model*model=&sysmon_main.model;
	bool generation_changed=model->refresh_generation!=sysmon_main.drawn_generation;
	(void)unused;
	sysmon_main.sync_pending=false;
	if(!sysmon_main.screen)return;
	/* Setting a label's text redraws it even when nothing changed; every refresh syncs. */
	sysmon_set_text(aux_m3_button_label(sysmon_main.pause),model->paused?LV_SYMBOL_PLAY:LV_SYMBOL_PAUSE);
	(void)aux_lv_set_accessible_name(sysmon_main.pause,
					 model->paused ? _("Resume") : _("Pause"));
	if(generation_changed){
		sysmon_main.drawn_generation=model->refresh_generation;
		sysmon_history_push(model->cpu_basis_points);
		sysmon_draw_summary();
	}
	if(generation_changed||sysmon_main.chart_flush_pending)sysmon_draw_chart();
	sysmon_draw_header();
	sysmon_draw_rows();
	if(sysmon_main.drawn_selected!=model->selected_view||sysmon_main.drawn_rows!=model->view_count){
		sysmon_main.drawn_selected=model->selected_view;
		sysmon_main.drawn_rows=model->view_count;
		lv_obj_invalidate(sysmon_main.table);
	}
	if(sysmon_main.follow_selection&&model->selected_view<model->view_count){
		int32_t height=sysmon_row_height(),top=(int32_t)model->selected_view*height;
		int32_t view=lv_obj_get_content_height(sysmon_main.table),scroll=lv_obj_get_scroll_y(sysmon_main.table);
		if(top<scroll)lv_obj_scroll_to_y(sysmon_main.table,top,LV_ANIM_OFF);
		else if(top+height>scroll+view)lv_obj_scroll_to_y(sysmon_main.table,top+height-view,LV_ANIM_OFF);
	}
	sysmon_main.follow_selection=false;
	sysmon_draw_details();
	sysmon_draw_snackbar();
	sysmon_draw_dialog();
	model->dirty=false;
	sysmon_arm();
}

static void sysmon_tick(lv_timer_t*timer){
	system_monitor_model*model=&sysmon_main.model;
	uint64_t now;
	(void)timer;
	if(!model->paused&&system_monitor_model_now(model,&now)==0&&now>=model->next_refresh_ms)
		(void)system_monitor_model_refresh(model,false);
	if(model->dirty)sysmon_schedule();
	sysmon_arm();
}

static lv_obj_t *sysmon_bar_action(
	lv_obj_t *bar, const char *icon, const char *name, lv_event_cb_t callback
)
{
	lv_obj_t *button = aux_m3_app_bar_action(bar, icon, NULL);

	aux_m3_app_bar_remove_focus(button);
	if (name && name[0])
		(void)aux_lv_set_accessible_name(button, name);
	lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);
	return button;
}

static lv_obj_t*sysmon_card_row(lv_obj_t*parent){
	lv_obj_t*row=lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, aux_m3_dp(8), 0);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_CLICKABLE);
	return row;
}

static void sysmon_build_cards(lv_obj_t*parent){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_display_t*disp=lv_obj_get_display(parent);
	bool narrow=disp&&lv_display_get_horizontal_resolution(disp)<aux_m3_dp(680);
	lv_obj_t*container,*row1,*row2,*extra;
	sysmon_main.card_count=0;
	sysmon_main.cards_collapsed=false;
	container=lv_obj_create(parent);
	lv_obj_remove_style_all(container);
	lv_obj_set_size(container,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(container,narrow?LV_FLEX_FLOW_COLUMN:LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_gap(container, aux_m3_dp(6), 0);
	lv_obj_set_style_pad_hor(container, aux_m3_dp(12), 0);
	lv_obj_set_style_pad_top(container, aux_m3_dp(4), 0);
	lv_obj_remove_flag(container,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(container,LV_OBJ_FLAG_CLICKABLE);
	row1=narrow?sysmon_card_row(container):container;
	row2=narrow?sysmon_card_row(container):container;

	extra=sysmon_card(row1,"CPU",&sysmon_main.cpu_value);
	sysmon_main.cpu_chart=lv_chart_create(extra);
	lv_obj_set_size(sysmon_main.cpu_chart,LV_PCT(100),LV_PCT(100));
	lv_chart_set_type(sysmon_main.cpu_chart,LV_CHART_TYPE_LINE);
	lv_chart_set_point_count(sysmon_main.cpu_chart,SYSMON_HISTORY_POINTS);
	lv_chart_set_range(sysmon_main.cpu_chart,LV_CHART_AXIS_PRIMARY_Y,0,100);
	lv_chart_set_div_line_count(sysmon_main.cpu_chart,0,0);
	/* Room for the line's width at 0% and 100%. */
	lv_obj_set_style_pad_ver(sysmon_main.cpu_chart,aux_m3_dp(2),0);
	lv_obj_set_style_pad_hor(sysmon_main.cpu_chart,0,0);
	lv_obj_set_style_line_width(sysmon_main.cpu_chart,aux_m3_dp(2),LV_PART_ITEMS);
	lv_obj_set_style_width(sysmon_main.cpu_chart,0,LV_PART_INDICATOR);
	lv_obj_set_style_height(sysmon_main.cpu_chart,0,LV_PART_INDICATOR);
	lv_obj_remove_flag(sysmon_main.cpu_chart,LV_OBJ_FLAG_CLICKABLE);
	sysmon_main.cpu_series=lv_chart_add_series(sysmon_main.cpu_chart,scheme->primary,LV_CHART_AXIS_PRIMARY_Y);

	extra=sysmon_card(row1,_("Memory"),&sysmon_main.memory_value);
	sysmon_main.memory_bar=lv_bar_create(extra);
	lv_obj_set_size(sysmon_main.memory_bar, LV_PCT(100), aux_m3_dp(4));
	lv_bar_set_range(sysmon_main.memory_bar,0,100);
	sysmon_main.memory_detail=sysmon_detail(extra);

	extra=sysmon_card(row2,_("Load"),&sysmon_main.load_value);
	aux_m3_text_set_role(sysmon_main.load_value, AUX_M3_TEXT_BODY);
	sysmon_main.uptime=sysmon_detail(extra);

	extra=sysmon_card(row2,_("Processes"),&sysmon_main.process_value);
	sysmon_main.process_detail=sysmon_detail(extra);
}

void sysmon_sync_now(void){
	if(sysmon_main.sync_pending)(void)lv_async_call_cancel(sysmon_sync,NULL);
	sysmon_sync(NULL);
}

void sysmon_teardown(void){
	if(sysmon_ticker)lv_timer_delete(sysmon_ticker);
	sysmon_ticker=NULL;
	if(sysmon_main.sync_pending)(void)lv_async_call_cancel(sysmon_sync,NULL);
	sysmon_main.sync_pending=false;
	if(sysmon_main.dialog)aux_lv_dialog_close(sysmon_main.dialog);
	sysmon_main.dialog=NULL;
	sysmon_main.screen=NULL;
}

void sysmon_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*bar,*strip,*button;
	char placeholder[64];
	(void)opaque;
	sysmon_main.screen=screen;
	sysmon_main.snackbar=NULL;
	sysmon_main.drawn_error[0]=0;
	sysmon_main.drawn_generation=0;
	sysmon_main.chart_pending=false;
	sysmon_main.chart_flush_pending=false;
	sysmon_main.drawn_selected=SYSTEM_MONITOR_NO_INDEX;
	/* A rebuild cleans the screen, but a dialog lives on the top layer. */
	if(sysmon_main.dialog)aux_lv_dialog_close(sysmon_main.dialog);
	sysmon_main.dialog=NULL;
	sysmon_main.dialog_kind=SYSTEM_MONITOR_CONFIRM_NONE;
	if(!sysmon_ticker)sysmon_ticker=lv_timer_create(sysmon_tick,1U,NULL);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(screen, aux_m3_dp(4), 0);
	if (!sysmon_main.table_font_px)
		sysmon_main.table_font_px = SYSMON_TABLE_FONT_DEFAULT_PX;

	bar = aux_m3_app_bar(screen, NULL, _("System Monitor"));
	sysmon_main.pause = sysmon_bar_action(bar, LV_SYMBOL_PAUSE, _("Pause"),
					      sysmon_pause_clicked);
	(void)sysmon_bar_action(bar, LV_SYMBOL_REFRESH, _("Refresh"),
				sysmon_refresh_clicked);
	sysmon_build_cards(screen);

	strip=lv_obj_create(screen);
	lv_obj_set_size(strip,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_pad_hor(strip,aux_m3_dp(16),0);
	lv_obj_remove_flag(strip,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(strip,LV_OBJ_FLAG_CLICKABLE);
	{
		lv_obj_t*pill=lv_obj_create(strip),*icon;
		lv_obj_set_size(pill,LV_PCT(100),LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(pill,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(pill,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_radius(pill,LV_RADIUS_CIRCLE,0);
		lv_obj_set_style_bg_color(pill,scheme->surface_container_high,0);
		lv_obj_set_style_bg_opa(pill,LV_OPA_COVER,0);
		lv_obj_set_style_border_width(pill,0,0);
		lv_obj_set_style_pad_hor(pill,aux_m3_dp(16),0);
		lv_obj_set_style_pad_ver(pill,aux_m3_dp(2),0);
		lv_obj_set_style_pad_column(pill,aux_m3_dp(10),0);
		lv_obj_remove_flag(pill,LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_remove_flag(pill,LV_OBJ_FLAG_CLICKABLE);
		icon=aux_m3_text(pill,AUX_M3_TEXT_BODY,SYSMON_ICON_SEARCH);
		aux_m3_text_set_variant(icon);
		sysmon_main.filter=lv_textarea_create(pill);
		lv_textarea_set_one_line(sysmon_main.filter,true);
		snprintf(placeholder,sizeof(placeholder),"%s",_("Process filter"));
		lv_textarea_set_placeholder_text(sysmon_main.filter,placeholder);
		lv_textarea_set_text(sysmon_main.filter,system_monitor_model_filter_text(&sysmon_main.model));
		lv_obj_set_flex_grow(sysmon_main.filter,1);
		lv_obj_set_style_bg_opa(sysmon_main.filter,LV_OPA_TRANSP,0);
		lv_obj_set_style_border_width(sysmon_main.filter,0,0);
		lv_obj_set_style_border_width(sysmon_main.filter,0,LV_STATE_FOCUSED);
		lv_obj_set_style_outline_width(sysmon_main.filter,0,LV_STATE_FOCUSED);
		lv_obj_set_style_outline_width(sysmon_main.filter,0,LV_STATE_FOCUS_KEY);
		lv_obj_set_style_pad_hor(sysmon_main.filter,0,0);
		lv_obj_set_style_pad_ver(sysmon_main.filter,aux_m3_dp(8),0);
	}
	lv_obj_add_event_cb(sysmon_main.filter,sysmon_filter_changed,LV_EVENT_VALUE_CHANGED,NULL);
	/*
	 * The filter keeps the focus for as long as the window is open; a blinking
	 * caret would wake the window thirty times a second to draw it twice.
	 */
	lv_obj_set_style_anim_duration(sysmon_main.filter,0,LV_PART_CURSOR);
	/* The theme sets the blink on the focused caret, which a plain cursor style does not outrank. */
	lv_obj_set_style_anim_duration(sysmon_main.filter,0,LV_PART_CURSOR|LV_STATE_FOCUSED);
	lv_obj_set_style_anim_duration(sysmon_main.filter,0,LV_PART_CURSOR|LV_STATE_FOCUSED|LV_STATE_FOCUS_KEY);
	/* Typing goes to the filter; arrows and Delete belong to the window. */
	lv_group_focus_obj(sysmon_main.filter);

	sysmon_main.header=sysmon_table(screen,true);
	lv_table_set_row_count(sysmon_main.header,1);
	lv_obj_set_style_border_side(sysmon_main.header,LV_BORDER_SIDE_BOTTOM,LV_PART_ITEMS);
	lv_obj_set_style_pad_hor(sysmon_main.header, aux_m3_dp(12), 0);
	lv_obj_set_style_text_font(sysmon_main.header,
				   aux_lv_font_px(sysmon_main.table_font_px), LV_PART_ITEMS);
	lv_obj_remove_flag(sysmon_main.header,LV_OBJ_FLAG_SCROLLABLE);
	sysmon_main.table=sysmon_table(screen,false);
	lv_obj_set_flex_grow(sysmon_main.table,1);
	lv_obj_set_style_pad_hor(sysmon_main.table, aux_m3_dp(12), 0);
	lv_obj_set_style_text_font(sysmon_main.table,
				   aux_lv_font_px(sysmon_main.table_font_px), LV_PART_ITEMS);
	lv_obj_set_style_border_width(sysmon_main.table,0,LV_PART_ITEMS);
	lv_obj_add_event_cb(sysmon_main.table,sysmon_table_scrolled,LV_EVENT_SCROLL,NULL);

	sysmon_main.details = lv_obj_create(screen);
	lv_obj_set_size(sysmon_main.details, LV_PCT(100), aux_m3_dp(56));
	lv_obj_set_style_bg_color(sysmon_main.details, scheme->surface_container, 0);
	lv_obj_set_style_bg_opa(sysmon_main.details, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(sysmon_main.details, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(sysmon_main.details, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(sysmon_main.details, LV_BORDER_SIDE_TOP, 0);
	lv_obj_set_style_pad_hor(sysmon_main.details,aux_m3_dp(16),0);
	lv_obj_set_style_pad_column(sysmon_main.details,aux_m3_dp(8),0);
	lv_obj_set_flex_flow(sysmon_main.details,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(sysmon_main.details,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(sysmon_main.details,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(sysmon_main.details,LV_OBJ_FLAG_CLICKABLE);
	sysmon_main.details_text=aux_m3_text(sysmon_main.details,AUX_M3_TEXT_BODY_SMALL,"");
	lv_label_set_long_mode(sysmon_main.details_text,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(sysmon_main.details_text,1);
	button=aux_m3_button(sysmon_main.details,AUX_M3_BUTTON_TONAL,NULL,_("Terminate"));
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,sysmon_signal_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)SYSTEM_MONITOR_CONFIRM_TERM);
	button=aux_m3_button(sysmon_main.details,AUX_M3_BUTTON_ERROR,NULL,_("Kill"));
	lv_group_remove_obj(button);
	lv_obj_add_event_cb(button,sysmon_signal_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)SYSTEM_MONITOR_CONFIRM_KILL);

	lv_obj_update_layout(screen);
	sysmon_columns(sysmon_main.header);
	sysmon_columns(sysmon_main.table);
	sysmon_sync(NULL);
}

static void sysmon_select_by(int64_t rows){
	sysmon_main.follow_selection=true;
	(void)system_monitor_model_move_selection(&sysmon_main.model,rows);
	sysmon_schedule();
}

static void sysmon_key(uint16_t code){
	system_monitor_model*model=&sysmon_main.model;
	int64_t page=lv_obj_get_content_height(sysmon_main.table)/(sysmon_row_height()?:1);
	if(model->confirmation!=SYSTEM_MONITOR_CONFIRM_NONE){
		if(code==KEY_ESC)sysmon_dialog_cancel(NULL);
		return;
	}
	switch(code){
	case KEY_UP:sysmon_select_by(-1);break;
	case KEY_DOWN:sysmon_select_by(1);break;
	case KEY_PAGEUP:sysmon_select_by(-(page?:1));break;
	case KEY_PAGEDOWN:sysmon_select_by(page?:1);break;
	case KEY_F5:sysmon_refresh_clicked(NULL);break;
	case KEY_DELETE:
		(void)system_monitor_model_request_signal(
			model,sysmon_main.shift?SYSTEM_MONITOR_CONFIRM_KILL:SYSTEM_MONITOR_CONFIRM_TERM
		);
		sysmon_schedule();
		break;
	case KEY_ESC:
		lv_textarea_set_text(sysmon_main.filter,"");
		break;
	default:break;
	}
}

static uint32_t sysmon_isqrt(uint64_t value)
{
	uint64_t res = 0, bit = 1ULL << 62;

	while (bit > value)
		bit >>= 2;
	while (bit) {
		if (value >= res + bit) {
			value -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)res;
}

static uint32_t sysmon_pinch_dist(void)
{
	int64_t dx = (int64_t)sysmon_main.pinch_x[1] - (int64_t)sysmon_main.pinch_x[0];
	int64_t dy = (int64_t)sysmon_main.pinch_y[1] - (int64_t)sysmon_main.pinch_y[0];

	return sysmon_isqrt((uint64_t)(dx * dx + dy * dy));
}

static void sysmon_apply_table_font(uint32_t px)
{
	const lv_font_t *font;

	if (px < SYSMON_TABLE_FONT_MIN_PX)
		px = SYSMON_TABLE_FONT_MIN_PX;
	if (px > SYSMON_TABLE_FONT_MAX_PX)
		px = SYSMON_TABLE_FONT_MAX_PX;
	if (sysmon_main.table_font_px == px)
		return;
	sysmon_main.table_font_px = px;
	font = aux_lv_font_px(px);
	if (sysmon_main.header) {
		lv_obj_set_style_text_font(sysmon_main.header, font, LV_PART_ITEMS);
		sysmon_columns(sysmon_main.header);
	}
	if (sysmon_main.table) {
		lv_obj_set_style_text_font(sysmon_main.table, font, LV_PART_ITEMS);
		sysmon_columns(sysmon_main.table);
		lv_obj_update_layout(sysmon_main.table);
		lv_obj_invalidate(sysmon_main.table);
	}
}

int sysmon_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN: {
		int32_t id = (int32_t)event->input.slot;
		int slot = -1;

		for (int i = 0; i < (int)sysmon_main.pinch_count; i++)
			if (sysmon_main.pinch_ids[i] == id)
				slot = i;
		if (slot < 0 && sysmon_main.pinch_count < 2U)
			slot = (int)sysmon_main.pinch_count++;
		if (slot >= 0) {
			sysmon_main.pinch_ids[slot] = id;
			sysmon_main.pinch_x[slot] = (int32_t)event->input.local_x;
			sysmon_main.pinch_y[slot] = (int32_t)event->input.local_y;
		}
		if (sysmon_main.pinch_count == 2U) {
			sysmon_main.pinch_start_dist = sysmon_pinch_dist();
			sysmon_main.pinch_start_font =
				sysmon_main.table_font_px ?: SYSMON_TABLE_FONT_DEFAULT_PX;
		}
		break;
	}
	case WINDOW_EVENT_TOUCH_MOTION: {
		int32_t id = (int32_t)event->input.slot;

		for (int i = 0; i < (int)sysmon_main.pinch_count; i++) {
			if (sysmon_main.pinch_ids[i] == id) {
				sysmon_main.pinch_x[i] = (int32_t)event->input.local_x;
				sysmon_main.pinch_y[i] = (int32_t)event->input.local_y;
			}
		}
		if (sysmon_main.pinch_count == 2U && sysmon_main.pinch_start_dist >= 24U) {
			uint32_t dist = sysmon_pinch_dist();

			if (dist >= 16U) {
				uint32_t target = (uint32_t)(
					((uint64_t)sysmon_main.pinch_start_font * dist +
					 sysmon_main.pinch_start_dist / 2U) /
					sysmon_main.pinch_start_dist
				);

				if (target != sysmon_main.table_font_px) {
					sysmon_apply_table_font(target);
					return AUX_LV_APP_EVENT_REDRAW;
				}
			}
		}
		break;
	}
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if (event->type == WINDOW_EVENT_TOUCH_CANCEL) {
			sysmon_main.pinch_count = 0;
			sysmon_main.pinch_start_dist = 0;
		} else {
			int32_t id = (int32_t)event->input.slot;

			for (int i = 0; i < (int)sysmon_main.pinch_count; i++) {
				if (sysmon_main.pinch_ids[i] == id) {
					if (i == 0 && sysmon_main.pinch_count == 2U) {
						sysmon_main.pinch_ids[0] = sysmon_main.pinch_ids[1];
						sysmon_main.pinch_x[0] = sysmon_main.pinch_x[1];
						sysmon_main.pinch_y[0] = sysmon_main.pinch_y[1];
					}
					sysmon_main.pinch_count--;
					sysmon_main.pinch_start_dist = 0;
					break;
				}
			}
		}
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		sysmon_main.shift=false;
		break;
	case WINDOW_EVENT_DESTROYED:return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(event->input.input_type!=EV_KEY)break;
		if(event->input.input_code==KEY_LEFTSHIFT||event->input.input_code==KEY_RIGHTSHIFT)
			sysmon_main.shift=event->input.input_value!=0;
		else if(event->input.input_value)sysmon_key(event->input.input_code);
		break;
	default:break;
	}
	return AUX_LV_APP_EVENT_NONE;
}
