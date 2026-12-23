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
#define CALENDAR_CLOCK_REFRESH_MS 60000U

static const char*calendar_day_names[7];

static void calendar_ui_sync(calendar_ui*ui){
	if(!ui->calendar)return;
	ui->mark=(lv_calendar_date_t){ui->selected.year,(int8_t)ui->selected.month,(int8_t)ui->selected.day};
	lv_calendar_set_highlighted_dates(ui->calendar,&ui->mark,1);
	(void)calendar_format(ui->selected,ui->text,sizeof(ui->text));
	if(ui->detail)lv_label_set_text(ui->detail,ui->text);
}

static void calendar_ui_focus_next(lv_obj_t *object)
{
	lv_group_t *group = lv_obj_get_group(object);

	if (!group)
		return;
	lv_group_focus_next(group);
}

static void calendar_ui_focus_prev(lv_obj_t *object)
{
	lv_group_t *group = lv_obj_get_group(object);

	if (!group)
		return;
	lv_group_focus_prev(group);
}

static bool calendar_ui_grid_enabled(lv_obj_t *grid, uint32_t button)
{
	return !lv_buttonmatrix_has_button_ctrl(grid, button, LV_BUTTONMATRIX_CTRL_DISABLED) &&
	       !lv_buttonmatrix_has_button_ctrl(grid, button, LV_BUTTONMATRIX_CTRL_HIDDEN);
}

static void calendar_ui_focus_grid(calendar_ui *ui)
{
	lv_obj_t *grid = lv_calendar_get_btnmatrix(ui->calendar);
	uint32_t selected = lv_buttonmatrix_get_selected_button(grid);
	const lv_calendar_date_t *shown = lv_calendar_get_showed_date(ui->calendar);
	lv_group_t *group = lv_obj_get_group(grid);
	uint32_t first, last, candidate;

	if (group)
		lv_group_focus_obj(grid);
	if (!shown || shown->year < 1 || shown->month < 1 || shown->month > 12)
		return;
	first =
	    7U + calendar_weekday((calendar_date){(uint16_t)shown->year, (uint8_t)shown->month, 1});
	last = first + calendar_month_days((uint16_t)shown->year, (uint8_t)shown->month);
	if (selected >= first && selected < last && calendar_ui_grid_enabled(grid, selected))
		return;
	candidate = first;
	if (ui->selected.year == (uint16_t)shown->year &&
	    ui->selected.month == (uint8_t)shown->month && ui->selected.day >= 1U &&
	    ui->selected.day <= last - first)
		candidate = first + ui->selected.day - 1U;
	if (!calendar_ui_grid_enabled(grid, candidate)) {
		for (candidate = first; candidate < last; candidate++)
			if (calendar_ui_grid_enabled(grid, candidate))
				break;
	}
	if (candidate < last)
		lv_buttonmatrix_set_selected_button(grid, candidate);
}

void calendar_ui_select(calendar_ui*ui,calendar_date date){
	if(!ui||!calendar_date_valid(date))return;
	ui->selected=date;
	calendar_ui_sync(ui);
}

static bool calendar_date_equal(calendar_date left,calendar_date right){
	return left.year==right.year&&left.month==right.month&&left.day==right.day;
}

static void calendar_ui_refresh_today(calendar_ui*ui){
	calendar_date previous,today;
	bool following_today;
	if(!ui)return;
	previous=ui->today;
	today=calendar_today();
	if(calendar_date_equal(previous,today))return;
	following_today=calendar_date_equal(ui->selected,previous);
	ui->today=today;
	if(ui->calendar)lv_calendar_set_today_date(ui->calendar,today.year,today.month,today.day);
	if(!following_today)return;
	ui->selected=today;
	if(ui->calendar){
		lv_calendar_set_showed_date(ui->calendar,today.year,today.month);
		calendar_ui_sync(ui);
	}
}

static void calendar_ui_clock_tick(lv_timer_t*timer){
	calendar_ui_refresh_today(lv_timer_get_user_data(timer));
}

void calendar_ui_show_today(calendar_ui*ui){
	if(!ui)return;
	calendar_ui_refresh_today(ui);
	if(ui->calendar){
		lv_calendar_set_showed_date(ui->calendar,ui->today.year,ui->today.month);
		calendar_ui_select(ui,ui->today);
	}else ui->selected=ui->today;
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

void calendar_ui_destroy(calendar_ui*ui){
	if(!ui)return;
	if(ui->clock_timer)lv_timer_delete(ui->clock_timer);
	ui->clock_timer=NULL;
}

/* The month in a card, the chosen day written out under it. */
void calendar_ui_build_surface(lv_obj_t*screen,void*opaque){
	static const char*const names[7]={N_("Sun"),N_("Mon"),N_("Tue"),N_("Wed"),N_("Thu"),N_("Fri"),N_("Sat")};
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	calendar_ui*ui=opaque;
	lv_obj_t*bar,*today,*page,*card,*header,*matrix;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,_("Calendar"));
	today=aux_m3_app_bar_action(bar,LV_SYMBOL_HOME,NULL);
	(void)aux_lv_set_accessible_name(today,_("Today"));
	lv_obj_add_event_cb(today,calendar_today_clicked,LV_EVENT_CLICKED,ui);
	page=aux_m3_page(screen);
	lv_obj_set_style_pad_top(page,aux_m3_dp(12),0);
	lv_obj_set_flex_align(page,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	card=aux_m3_card(page,AUX_M3_CARD_FILLED);
	lv_obj_set_width(card,LV_PCT(100));
	lv_obj_set_style_max_width(card,aux_m3_dp(CALENDAR_GRID_MAX_DP),0);
	lv_obj_set_style_pad_all(card,aux_m3_dp(8),0);
	for(unsigned index=0;index<7U;index++)calendar_day_names[index]=_(names[index]);
	ui->calendar=lv_calendar_create(card);
	lv_group_remove_obj(ui->calendar);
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
	lv_group_add_obj(lv_group_get_default(), lv_obj_get_child(header, 0));
	lv_group_add_obj(lv_group_get_default(), lv_obj_get_child(header, -1));
	matrix = lv_calendar_get_btnmatrix(ui->calendar);
	lv_obj_set_height(matrix, aux_m3_dp(CALENDAR_GRID_MIN_DP));
	lv_obj_set_style_bg_opa(matrix, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(matrix, 0, 0);
	lv_obj_set_style_pad_column(matrix, aux_m3_dp(8), 0);
	lv_obj_set_style_pad_row(matrix, aux_m3_dp(4), 0);
	lv_obj_set_style_text_color(matrix, scheme->on_surface, LV_PART_ITEMS);
	lv_obj_set_style_radius(matrix, LV_RADIUS_CIRCLE, LV_PART_ITEMS);
	lv_obj_add_event_cb(ui->calendar, calendar_day_chosen, LV_EVENT_VALUE_CHANGED, ui);
	lv_group_add_obj(lv_group_get_default(), matrix);
	lv_calendar_set_today_date(ui->calendar, ui->today.year, ui->today.month, ui->today.day);
	lv_calendar_set_showed_date(ui->calendar, ui->selected.year, ui->selected.month);
	{
		lv_obj_t *summary = aux_m3_card(page, AUX_M3_CARD_FILLED);
		lv_obj_t *btn;

		lv_obj_set_width(summary, LV_PCT(100));
		lv_obj_set_style_max_width(summary, aux_m3_dp(CALENDAR_GRID_MAX_DP), 0);
		lv_obj_set_height(summary, LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(summary, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(summary, LV_FLEX_ALIGN_SPACE_BETWEEN,
				      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_hor(summary, aux_m3_dp(16), 0);
		lv_obj_set_style_pad_ver(summary, aux_m3_dp(14), 0);
		lv_obj_set_style_pad_column(summary, aux_m3_dp(12), 0);
		ui->detail = aux_m3_text(summary, AUX_M3_TEXT_TITLE_MEDIUM, "");
		lv_obj_set_flex_grow(ui->detail, 1);
		lv_label_set_long_mode(ui->detail, LV_LABEL_LONG_WRAP);
		btn = aux_m3_button(summary, AUX_M3_BUTTON_TONAL, NULL, _("Today"));
		lv_obj_add_event_cb(btn, calendar_today_clicked, LV_EVENT_CLICKED, ui);
	}
	calendar_ui_sync(ui);
	if(!ui->clock_timer)
		ui->clock_timer=lv_timer_create(calendar_ui_clock_tick,CALENDAR_CLOCK_REFRESH_MS,ui);
	lv_group_focus_obj(lv_obj_get_child(header, 0));
}

void calendar_ui_build(lv_obj_t*screen,void*opaque){
	calendar_ui_build_surface(screen,opaque);
}

/* Escape closes the window, as in the other tools. */
int calendar_ui_event(const struct window_event*event,void*opaque){
	calendar_ui *ui = opaque;
	if(!event)return 0;
	if ((event->flags & WINDOW_EVENT_OVERFLOW) ||
	    event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT ||
	    event->type == WINDOW_EVENT_KEYBOARD_RESET)
		ui->shift_left = ui->shift_right = false;
	if (event->type == WINDOW_EVENT_KEYBOARD_KEY && event->input.input_type == EV_KEY) {
		uint16_t code = event->input.input_code;
		int32_t value = event->input.input_value;

		if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) {
			if (code == KEY_LEFTSHIFT)
				ui->shift_left = value != 0;
			else
				ui->shift_right = value != 0;
			return AUX_LV_APP_EVENT_NONE;
		}
		if (code == KEY_ESC && value == 1)
			return AUX_LV_APP_EVENT_QUIT;
		if (value == 1) {
			lv_obj_t *focused = lv_group_get_focused(lv_group_get_default());
			lv_obj_t *header = lv_obj_get_child(ui->calendar, 0);
			lv_obj_t *grid = lv_calendar_get_btnmatrix(ui->calendar);

			if (code == KEY_TAB) {
				lv_group_t *group = lv_obj_get_group(focused);
				lv_obj_t *before = focused;

				if (group) {
					lv_group_set_editing(group, false);
					if (ui->shift_left || ui->shift_right)
						calendar_ui_focus_prev(focused);
					else
						calendar_ui_focus_next(focused);
					if (lv_group_get_focused(group) == grid && before != grid)
						calendar_ui_focus_grid(ui);
					if (lv_group_get_focused(group) != before)
						return AUX_LV_APP_EVENT_REDRAW;
				}
				return AUX_LV_APP_EVENT_NONE;
			}
			if ((code == KEY_LEFT || code == KEY_RIGHT) &&
			    (focused == lv_obj_get_child(header, 0) ||
			     focused == lv_obj_get_child(header, -1))) {
				lv_group_t *group = lv_group_get_default();
				lv_obj_t *before = focused;

				lv_group_set_editing(group, false);
				if (focused == lv_obj_get_child(header, 0)) {
					if (code == KEY_RIGHT)
						lv_group_focus_obj(lv_obj_get_child(header, -1));
					else
						calendar_ui_focus_prev(focused);
				} else if (code == KEY_RIGHT)
					calendar_ui_focus_grid(ui);
				else
					calendar_ui_focus_prev(focused);
				if (lv_group_get_focused(group) != before)
					return AUX_LV_APP_EVENT_REDRAW;
				return AUX_LV_APP_EVENT_NONE;
			}
			if (focused == grid)
				return AUX_LV_APP_EVENT_NONE;
		}
	}
	return AUX_LV_APP_EVENT_NONE;
}
