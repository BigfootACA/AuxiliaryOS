/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../calendar-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

static unsigned failures;
static window_fake window_mock;
static calendar_ui ui;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_dates(void){
	char text[CALENDAR_TEXT_MAX];
	check(calendar_month_days(2024,2)==29&&calendar_month_days(2023,2)==28&&
		calendar_month_days(1900,2)==28&&calendar_month_days(2000,2)==29&&
		calendar_month_days(2026,4)==30&&!calendar_month_days(2026,13),
		"month lengths follow the Gregorian leap years");
	check(calendar_weekday((calendar_date){2026,10,23})==5&&calendar_weekday((calendar_date){2000,1,1})==6&&
		calendar_weekday((calendar_date){2024,2,29})==4,"weekdays come out of the date");
	check(!calendar_date_valid((calendar_date){2023,2,29})&&calendar_date_valid((calendar_date){2024,2,29}),
		"only days the month has are dates");
	(void)gui_i18n_set_locale("en");
	check(calendar_format((calendar_date){2026,10,23},text,sizeof(text))&&
		!strcmp(text,"Friday, 23 October 2026"),"English writes the weekday, day, month and year");
	check(gui_i18n_set_locale("zh-CN")&&calendar_format((calendar_date){2026,10,23},text,sizeof(text))&&
		!strcmp(text,"2026年10月23日 星期五"),"Chinese writes year, month, day and weekday");
	(void)gui_i18n_set_locale("en");
	check(!calendar_format((calendar_date){2026,2,30},text,sizeof(text))&&!text[0],
		"an invalid date is not written");
}

static void test_window(void){
	struct aux_lv_window_create options={
		.width=440,
		.height=560,
		.title="Calendar",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	calendar_date day15={2026,10,15};
	const struct window_accessibility_node*today=NULL;
	aux_lv_window*window;
	lv_obj_t*screen;
	char expected[CALENDAR_TEXT_MAX];
	struct timespec old_time={0},corrected_time={.tv_sec=1761177600};
	bool old_time_valid=false;
	window_fake_init(&window_mock,800,600);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a calendar window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	calendar_ui_init(&ui,(calendar_date){1970,1,1});
	calendar_ui_build(screen,&ui);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&ui.calendar&&
		lv_calendar_get_showed_date(ui.calendar)->month==1&&
		lv_calendar_get_today_date(ui.calendar)->day==1&&
		!strcmp(lv_label_get_text(ui.detail),"Thursday, 1 January 1970"),
		"the window opens with the date available at startup");
	old_time_valid=clock_gettime(CLOCK_REALTIME,&old_time)==0;
	check(old_time_valid&&clock_settime(CLOCK_REALTIME,&corrected_time)==0,
		"the test advances realtime after the Calendar opened");
	{
		calendar_date now=calendar_today();
		aux_lv_tick(60000);
		aux_lv_timer_handler();
		(void)calendar_format(now,expected,sizeof(expected));
		check(now.year==2025&&now.month==10&&now.day==23&&
			ui.today.year==now.year&&ui.today.month==now.month&&ui.today.day==now.day&&
			ui.selected.year==now.year&&ui.selected.month==now.month&&ui.selected.day==now.day&&
			lv_calendar_get_showed_date(ui.calendar)->month==now.month&&
			!strcmp(lv_label_get_text(ui.detail),expected),
			"a realtime correction refreshes today's date in the open calendar");
	}
	/* The fifteenth's cell: the day names, then the days before the first, then fourteen days. */
	day15=(calendar_date){ui.today.year,ui.today.month,15};
	lv_buttonmatrix_set_selected_button(
		lv_calendar_get_btnmatrix(ui.calendar),7U+calendar_weekday(
			(calendar_date){ui.today.year,ui.today.month,1}
		)+14U
	);
	lv_obj_send_event(ui.calendar,LV_EVENT_VALUE_CHANGED,NULL);
	(void)calendar_format(day15,expected,sizeof(expected));
	check(ui.selected.day==15&&!strcmp(lv_label_get_text(ui.detail),expected)&&
		lv_calendar_get_highlighted_dates_num(ui.calendar)==1,
		"choosing a day marks it and writes it out");
	check(aux_lv_window_poll(window,300)==0&&
		(today=window_fake_accessibility_find(&window_mock,"Today",WINDOW_ACCESSIBILITY_ROLE_BUTTON)),
		"the today button is read by what it does");
	if(today){
		calendar_date now=calendar_today();
		window_fake_accessibility_action(&window_mock,today->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		check(aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,0)==0&&
			ui.selected.year==now.year&&ui.selected.month==now.month&&ui.selected.day==now.day&&
			lv_calendar_get_showed_date(ui.calendar)->month==now.month,
			"today brings back this month with today chosen");
	}
	if(old_time_valid)(void)clock_settime(CLOCK_REALTIME,&old_time);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
}

int main(void){
	(void)textdomain("calendar");
	test_dates();
	test_window();
	if(failures){
		printf("calendar selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("calendar selftest: all checks passed");
	return 0;
}
