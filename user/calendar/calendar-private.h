/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CALENDAR_PRIVATE_H
#define AUXILIARYOS_USER_CALENDAR_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<lvgl.h>
#include<sys/window.h>

#define CALENDAR_TEXT_MAX 96U

typedef struct calendar_date calendar_date;
typedef struct calendar_ui calendar_ui;

struct calendar_date{
	uint16_t year;
	uint8_t month;
	uint8_t day;
};

struct calendar_ui{
	lv_obj_t*screen;
	lv_obj_t*calendar;
	lv_obj_t*detail;
	lv_timer_t*clock_timer;
	bool shift_left, shift_right;
	calendar_date today;
	calendar_date selected;
	/* The day marked as chosen, which the calendar reads from here. */
	lv_calendar_date_t mark;
	char text[CALENDAR_TEXT_MAX];
};

extern bool calendar_date_valid(calendar_date date);
extern unsigned calendar_month_days(uint16_t year,uint8_t month);
/* 0 for Sunday through 6 for Saturday. */
extern unsigned calendar_weekday(calendar_date date);
/* The date in words, in the order the locale writes it; the length, or 0 for an invalid date. */
extern size_t calendar_format(calendar_date date,char*buffer,size_t size);
/* Today by the local clock. */
extern calendar_date calendar_today(void);

extern void calendar_ui_init(calendar_ui*ui,calendar_date today);
extern void calendar_ui_destroy(calendar_ui*ui);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void calendar_ui_build(lv_obj_t*screen,void*opaque);
/* Shared complete calendar surface used by native and XML hosts. */
extern void calendar_ui_build_surface(lv_obj_t*screen,void*opaque);
extern int calendar_ui_event(const struct window_event*event,void*opaque);
extern void calendar_ui_select(calendar_ui*ui,calendar_date date);
/* Back to today's month, today chosen. */
extern void calendar_ui_show_today(calendar_ui*ui);

#endif
