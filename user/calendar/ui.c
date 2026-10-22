/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calendar-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<string.h>

/* The month grid at its fullest, and the least it shrinks to before the page scrolls. */
#define CALENDAR_GRID_MAX_DP 560
#define CALENDAR_GRID_MIN_DP 280
#define CALENDAR_HEADER_DP 48
#define CALENDAR_ARROW_DP 40

static const char*calendar_day_names[7];

static void calendar_ui_sync(calendar_ui*ui){
	if(!ui->calendar)return;
	ui->mark=(lv_calendar_date_t){ui->selected.year,(int8_t)ui->selected.month,(int8_t)ui->selected.day};
	lv_calendar_set_highlighted_dates(ui->calendar,&ui->mark,1);
	(void)calendar_format(ui->selected,ui->text,sizeof(ui->text));
	if(ui->detail)lv_label_set_text(ui->detail,ui->text);
}

void calendar_ui_select(calendar_ui*ui,calendar_date date){
	if(!ui||!calendar_date_valid(date))return;
	ui->selected=date;
	calendar_ui_sync(ui);
}

void calendar_ui_show_today(calendar_ui*ui){
	if(!ui)return;
	ui->today=calendar_today();
	if(ui->calendar){
		lv_calendar_set_today_date(ui->calendar,ui->today.year,ui->today.month,ui->today.day);
		lv_calendar_set_showed_date(ui->calendar,ui->today.year,ui->today.month);
	}
	calendar_ui_select(ui,ui->today);
}

static void calendar_day_chosen(lv_event_t*event){
	calendar_ui*ui=lv_event_get_user_data(event);
	lv_calendar_date_t date;
	if(lv_calendar_get_pressed_date(ui->calendar,&date)!=LV_RESULT_OK)return;
	calendar_ui_select(ui,(calendar_date){date.year,(uint8_t)date.month,(uint8_t)date.day});
}

static void calendar_today_clicked(lv_event_t*event){
	calendar_ui_show_today(lv_event_get_user_data(event));
}

void calendar_ui_init(calendar_ui*ui,calendar_date today){
	memset(ui,0,sizeof(*ui));
	ui->today=ui->selected=today;
}

/* The month in a card, the chosen day written out under it. */
void calendar_ui_build(lv_obj_t*screen,void*opaque){
	static const char*const names[7]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	calendar_ui*ui=opaque;
	lv_obj_t*bar,*today,*page,*card,*header,*matrix;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,gui_i18n_tr("Calendar"));
	today=aux_m3_app_bar_action(bar,LV_SYMBOL_HOME,NULL);
	(void)aux_lv_set_accessible_name(today,gui_i18n_tr("Today"));
	lv_obj_add_event_cb(today,calendar_today_clicked,LV_EVENT_CLICKED,ui);
	page=aux_m3_page(screen);
	lv_obj_set_flex_align(page,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	card=aux_m3_card(page,AUX_M3_CARD_FILLED);
	lv_obj_set_width(card,LV_PCT(100));
	lv_obj_set_style_max_width(card,aux_m3_dp(CALENDAR_GRID_MAX_DP),0);
	lv_obj_set_style_pad_all(card,aux_m3_dp(8),0);
	for(unsigned index=0;index<7U;index++)calendar_day_names[index]=gui_i18n_tr(names[index]);
	ui->calendar=lv_calendar_create(card);
	lv_obj_set_width(ui->calendar,LV_PCT(100));
	lv_obj_set_height(ui->calendar,LV_SIZE_CONTENT);
	lv_obj_set_style_min_height(ui->calendar,aux_m3_dp(CALENDAR_GRID_MIN_DP),0);
	lv_obj_set_style_bg_opa(ui->calendar,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(ui->calendar,0,0);
	lv_obj_set_style_pad_all(ui->calendar,0,0);
	lv_calendar_set_day_names(ui->calendar,calendar_day_names);
	/* LVGL sizes the header for its own buttons; Material ones are taller and would be clipped. */
	header=lv_calendar_header_arrow_create(ui->calendar);
	lv_obj_set_height(header,aux_m3_dp(CALENDAR_HEADER_DP));
	lv_obj_set_style_pad_ver(header,0,0);
	lv_obj_set_flex_align(header,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_size(lv_obj_get_child(header,0),aux_m3_dp(CALENDAR_ARROW_DP),aux_m3_dp(CALENDAR_ARROW_DP));
	lv_obj_set_size(lv_obj_get_child(header,-1),aux_m3_dp(CALENDAR_ARROW_DP),aux_m3_dp(CALENDAR_ARROW_DP));
	matrix=lv_calendar_get_btnmatrix(ui->calendar);
	lv_obj_set_height(matrix,aux_m3_dp(CALENDAR_GRID_MIN_DP));
	lv_obj_set_style_bg_opa(matrix,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(matrix,0,0);
	lv_obj_set_style_text_color(matrix,scheme->on_surface,LV_PART_ITEMS);
	lv_obj_set_style_radius(matrix,LV_RADIUS_CIRCLE,LV_PART_ITEMS);
	lv_obj_add_event_cb(ui->calendar,calendar_day_chosen,LV_EVENT_VALUE_CHANGED,ui);
	lv_calendar_set_today_date(ui->calendar,ui->today.year,ui->today.month,ui->today.day);
	lv_calendar_set_showed_date(ui->calendar,ui->selected.year,ui->selected.month);
	ui->detail=aux_m3_text(page,AUX_M3_TEXT_TITLE,"");
	lv_obj_set_style_pad_top(ui->detail,aux_m3_dp(16),0);
	calendar_ui_sync(ui);
}

/* Escape closes the window, as in the other tools. */
int calendar_ui_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event)return 0;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_type==EV_KEY&&
		event->input.input_code==KEY_ESC&&event->input.input_value==1)return AUX_LV_APP_EVENT_QUIT;
	return AUX_LV_APP_EVENT_NONE;
}
