/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../calendar-private.h"
#include"../../gui/tests/window-fake.h"
#include <gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include <linux/input-event-codes.h>
#include <linux/input.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

static unsigned failures;
static window_fake window_mock;
static calendar_ui ui;
static int app_result;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static lv_obj_t*calendar_find_button(lv_obj_t*object,const char*name){
	const char*accessible=aux_lv_get_accessible_name(object);
	if(accessible&&name&&!strcmp(accessible,name)&&
		lv_obj_check_type(object,&lv_button_class))return object;
	if(name&&lv_obj_check_type(object,&lv_button_class))
		for(uint32_t index=0;index<lv_obj_get_child_count(object);index++){
			lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
			if(lv_obj_check_type(child,&lv_label_class)&&
				!strcmp(lv_label_get_text(child),name))return object;
		}
	for(uint32_t index=0;index<lv_obj_get_child_count(object);index++){
		lv_obj_t*found=calendar_find_button(lv_obj_get_child(object,(int32_t)index),name);
		if(found)return found;
	}
	return NULL;
}

static const struct window_accessibility_node*calendar_find_accessibility_button(
	const lv_obj_t*object,const char*name
){
	lv_area_t area;
	size_t length=strlen(name);
	lv_obj_get_coords((lv_obj_t*)object,&area);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_BUTTON||node->name_length!=length||
			(size_t)node->name_offset+length>sizeof(window_mock.accessibility_text)||
			memcmp(window_mock.accessibility_text+node->name_offset,name,length))continue;
		if(node->x==area.x1&&node->y==area.y1&&
			node->width==(uint64_t)lv_area_get_width(&area)&&
			node->height==(uint64_t)lv_area_get_height(&area))return node;
	}
	return NULL;
}

static void input_key(aux_lv_window *window, uint16_t code, int32_t value)
{
	window_fake_events(
	    &window_mock,
	    &(struct window_event){
		.version = WINDOW_ABI_VERSION,
		.type = WINDOW_EVENT_KEYBOARD_KEY,
		.input = {.input_type = EV_KEY, .input_code = code, .input_value = value},
	    },
	    1);
	check(aux_lv_window_dispatch_input(window) == 0,
	      "the calendar dispatches a keyboard event");
	aux_lv_tick(1);
	aux_lv_timer_handler();
	aux_lv_timer_handler();
}

static void press_key(aux_lv_window *window, uint16_t code)
{
	input_key(window, code, 1);
	input_key(window, code, 0);
}

static void input_reset(aux_lv_window *window, uint32_t type)
{
	window_fake_events(&window_mock,
			   &(struct window_event){
			       .version = WINDOW_ABI_VERSION,
			       .type = type,
			   },
			   1);
	check(aux_lv_window_dispatch_input(window) == 0,
	      "the calendar dispatches a keyboard reset");
}

static void press_shift_tab(aux_lv_window *window)
{
	struct window_event events[4] = {
	    {.version = WINDOW_ABI_VERSION,
	     .type = WINDOW_EVENT_KEYBOARD_KEY,
	     .input = {.input_type = EV_KEY, .input_code = KEY_LEFTSHIFT, .input_value = 1}},
	    {.version = WINDOW_ABI_VERSION,
	     .type = WINDOW_EVENT_KEYBOARD_KEY,
	     .input = {.input_type = EV_KEY, .input_code = KEY_TAB, .input_value = 1}},
	    {.version = WINDOW_ABI_VERSION,
	     .type = WINDOW_EVENT_KEYBOARD_KEY,
	     .input = {.input_type = EV_KEY, .input_code = KEY_TAB, .input_value = 0}},
	    {.version = WINDOW_ABI_VERSION,
	     .type = WINDOW_EVENT_KEYBOARD_KEY,
	     .input = {.input_type = EV_KEY, .input_code = KEY_LEFTSHIFT, .input_value = 0}},
	};
	window_fake_events(&window_mock, events, 4);
	check(aux_lv_window_dispatch_input(window) == 0, "the calendar dispatches Shift+Tab");
	aux_lv_tick(1);
	aux_lv_timer_handler();
	aux_lv_timer_handler();
}

static void observe_window_event(void *opaque, aux_lv_window *window,
				 const struct window_event *event)
{
	calendar_ui *ui = opaque;
	int result = calendar_ui_event(event, ui);

	app_result = result;
	if (result == AUX_LV_APP_EVENT_REDRAW)
		aux_lv_window_consume_input(window);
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
	struct aux_lv_window_create options = {
	    .width = 440,
	    .height = 560,
	    .title = "Calendar",
	    .ops = &window_fake_ops,
	    .ops_opaque = &window_mock,
	    .event_observer = observe_window_event,
	    .event_opaque = &ui,
	};
	calendar_date day15={2026,10,15};
	const struct window_accessibility_node*today=NULL;
	lv_obj_t *header, *previous, *next, *bar, *page, *summary;
	lv_obj_t *today_action, *today_summary, *grid;
	uint32_t selected_before, selected_after, day15_button;
	unsigned int attempts;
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
	page=lv_obj_get_parent(lv_obj_get_parent(ui.calendar));
	bar=NULL;
	for(uint32_t index=0;index<lv_obj_get_child_count(screen);index++){
		lv_obj_t*object=lv_obj_get_child(screen,(int32_t)index);
		if(object!=page&&calendar_find_button(object,_("Today"))){bar=object;break;}
	}
	summary=page?lv_obj_get_child(page,-1):NULL;
	header = lv_obj_get_child(ui.calendar, 0);
	previous = lv_obj_get_child(header, 0);
	next = lv_obj_get_child(header, -1);
	today_action = bar?calendar_find_button(bar, _("Today")):NULL;
	today_summary = summary?calendar_find_button(summary, _("Today")):NULL;
	check(today_action!=NULL&&today_summary!=NULL&&today_action!=today_summary,
		"the calendar exposes separate app-bar and summary Today actions");
	grid = lv_calendar_get_btnmatrix(ui.calendar);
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
	/* Run keyboard navigation against a stable date after the clock correction. */
	day15 = (calendar_date){2026, 10, 15};
	calendar_ui_select(&ui, (calendar_date){2026, 10, 23});
	lv_calendar_set_showed_date(ui.calendar, 2026, 10);
	lv_group_focus_obj(previous);
	check(lv_calendar_get_showed_date(ui.calendar)->month == 10 &&
		!strcmp(lv_label_get_text(ui.detail), "Friday, 23 October 2026"),
		"the keyboard checks use the selected October 2026 month");
	check(lv_group_get_focused(lv_group_get_default()) == previous,
	      "the calendar header owns initial keyboard focus");
	press_key(window, KEY_ENTER);
	check(lv_calendar_get_showed_date(ui.calendar)->month == 9,
	      "Enter activates previous month from the header");
	lv_calendar_set_showed_date(ui.calendar, 2026, 9);
	lv_group_focus_obj(next);
	press_key(window, KEY_ENTER);
	check(lv_calendar_get_showed_date(ui.calendar)->month == 10,
	      "Enter activates next month from the header");
	lv_group_focus_obj(previous);
	input_key(window, KEY_A, 1);
	check(app_result == AUX_LV_APP_EVENT_NONE &&
		  lv_group_get_focused(lv_group_get_default()) == previous,
	      "unrelated keys do not move header focus");
	input_key(window, KEY_A, 0);
	lv_group_focus_obj(previous);
	input_key(window, KEY_ESC, 1);
	check(app_result == AUX_LV_APP_EVENT_QUIT, "Escape quits from the header");
	input_key(window, KEY_ESC, 0);
	lv_group_focus_obj(grid);
	input_key(window, KEY_ESC, 1);
	check(app_result == AUX_LV_APP_EVENT_QUIT, "Escape quits from the grid");
	input_key(window, KEY_ESC, 0);
	lv_group_focus_obj(previous);
	input_key(window, KEY_LEFTSHIFT, 1);
	input_key(window, KEY_RIGHTSHIFT, 1);
	input_key(window, KEY_LEFTSHIFT, 0);
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == today_action,
	      "one held Shift keeps Tab moving backward");
	input_key(window, KEY_RIGHTSHIFT, 0);
	lv_group_focus_obj(previous);
	input_key(window, KEY_LEFTSHIFT, 1);
	input_reset(window, WINDOW_EVENT_KEYBOARD_FOCUS_OUT);
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "focus loss clears a held Shift");
	input_key(window, KEY_LEFTSHIFT, 0);
	lv_group_focus_obj(previous);
	input_key(window, KEY_LEFTSHIFT, 1);
	input_reset(window, WINDOW_EVENT_KEYBOARD_RESET);
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "keyboard reset clears a held Shift");
	input_key(window, KEY_LEFTSHIFT, 0);
	lv_group_focus_obj(previous);
	input_key(window, KEY_LEFTSHIFT, 1);
	window_fake_events(
	    &window_mock,
	    &(struct window_event){
		.version = WINDOW_ABI_VERSION,
		.type = WINDOW_EVENT_KEYBOARD_KEY,
		.flags = WINDOW_EVENT_OVERFLOW,
		.input = {.input_type = EV_KEY, .input_code = KEY_TAB, .input_value = 1},
	    },
	    1);
	check(aux_lv_window_dispatch_input(window) == 0, "the calendar dispatches overflow");
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "overflow clears Shift before processing its key");
	input_key(window, KEY_TAB, 0);
	input_key(window, KEY_LEFTSHIFT, 0);
	lv_group_focus_obj(previous);
	calendar_ui_select(&ui, (calendar_date){2026, 10, 25});
	lv_group_focus_obj(next);
	lv_buttonmatrix_set_selected_button(grid, LV_BUTTONMATRIX_BUTTON_NONE);
	check(lv_buttonmatrix_get_selected_button(grid) == LV_BUTTONMATRIX_BUTTON_NONE,
	      "fresh grid has no selected day before Tab entry");
	press_key(window, KEY_TAB);
	selected_before = 7U + calendar_weekday((calendar_date){2026, 10, 1}) + 24U;
	check(lv_buttonmatrix_get_selected_button(grid) == selected_before &&
		  !lv_buttonmatrix_has_button_ctrl(grid, selected_before,
						   LV_BUTTONMATRIX_CTRL_DISABLED),
	      "fresh Tab entry selects an enabled chosen day");
	calendar_ui_select(&ui, (calendar_date){2026, 10, 23});
	press_key(window, KEY_ENTER);
	check(ui.selected.year == 2026 && ui.selected.month == 10 && ui.selected.day == 25,
	      "Enter activates the fresh Tab selection");
	lv_group_focus_obj(next);
	calendar_ui_select(&ui, (calendar_date){2026, 10, 25});
	lv_obj_send_event(grid, LV_EVENT_PRESS_LOST, NULL);
	press_key(window, KEY_RIGHT);
	check(lv_buttonmatrix_get_selected_button(grid) == selected_before &&
		  !lv_buttonmatrix_has_button_ctrl(grid, selected_before,
						   LV_BUTTONMATRIX_CTRL_DISABLED),
	      "fresh Right entry selects an enabled chosen day");
	calendar_ui_select(&ui, (calendar_date){2026, 10, 23});
	press_key(window, KEY_ENTER);
	check(ui.selected.year == 2026 && ui.selected.month == 10 && ui.selected.day == 25,
	      "Enter activates the fresh Right selection");
	press_key(window, KEY_RIGHT);
	selected_after = lv_buttonmatrix_get_selected_button(grid);
	press_shift_tab(window);
	press_key(window, KEY_TAB);
	check(lv_buttonmatrix_get_selected_button(grid) == selected_after,
	      "grid reentry preserves a valid keyboard selection");
	lv_group_focus_obj(next);
	lv_calendar_set_showed_date(ui.calendar, 2026, 9);
	lv_obj_send_event(grid, LV_EVENT_PRESS_LOST, NULL);
	press_key(window, KEY_TAB);
	selected_before = 7U + calendar_weekday((calendar_date){2026, 9, 1});
	check(lv_buttonmatrix_get_selected_button(grid) == selected_before &&
		  !lv_buttonmatrix_has_button_ctrl(grid, selected_before,
						   LV_BUTTONMATRIX_CTRL_DISABLED),
	      "entry selects an enabled day in a different displayed month");
	press_key(window, KEY_ENTER);
	check(ui.selected.year == 2026 && ui.selected.month == 9 && ui.selected.day == 1,
	      "Enter activates the displayed month selection");
	lv_calendar_set_showed_date(ui.calendar, 2026, 10);
	lv_group_focus_obj(next);
	calendar_ui_select(&ui, (calendar_date){2026, 10, 25});
	selected_before = 7U + calendar_weekday((calendar_date){2026, 10, 1}) + 24U;
	lv_buttonmatrix_set_button_ctrl(grid, selected_before, LV_BUTTONMATRIX_CTRL_DISABLED);
	lv_buttonmatrix_set_selected_button(grid, selected_before);
	press_key(window, KEY_TAB);
	selected_after = lv_buttonmatrix_get_selected_button(grid);
	check(selected_after != selected_before && selected_after != LV_BUTTONMATRIX_BUTTON_NONE &&
		  !lv_buttonmatrix_has_button_ctrl(grid, selected_after,
						   LV_BUTTONMATRIX_CTRL_DISABLED),
	      "entry replaces a disabled selection with an enabled day");
	lv_buttonmatrix_clear_button_ctrl(grid, selected_before, LV_BUTTONMATRIX_CTRL_DISABLED);
	calendar_ui_select(&ui, (calendar_date){2026, 10, 23});
	lv_group_focus_obj(previous);
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "the calendar header moves focus to the next action");
	press_key(window, KEY_LEFT);
	check(lv_group_get_focused(lv_group_get_default()) == previous,
	      "Left moves focus back to the first header action");
	press_key(window, KEY_RIGHT);
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "Right moves focus forward in the header");
	press_key(window, KEY_RIGHT);
	check(lv_group_get_focused(lv_group_get_default()) == grid,
	      "the calendar header moves focus to the month grid");
	aux_lv_tick(33);
	aux_lv_timer_handler();
	selected_before = lv_buttonmatrix_get_selected_button(grid);
	press_key(window, KEY_RIGHT);
	selected_after = lv_buttonmatrix_get_selected_button(grid);
	check(selected_before != selected_after && selected_after != LV_BUTTONMATRIX_BUTTON_NONE,
	      "the month grid moves its keyboard selection with Right");
	day15_button = 7U + calendar_weekday((calendar_date){2026, 10, 1}) + 14U;
	for (attempts = 0;
	     attempts < 80U && lv_buttonmatrix_get_selected_button(grid) != day15_button;
	     attempts++)
		press_key(window, KEY_RIGHT);
	check(lv_buttonmatrix_get_selected_button(grid) == day15_button,
	      "the month grid reaches the chosen day with Right");
	press_key(window, KEY_ENTER);
	(void)calendar_format(day15,expected,sizeof(expected));
	check(ui.selected.day == 15 && !strcmp(lv_label_get_text(ui.detail), expected) &&
		  lv_calendar_get_highlighted_dates_num(ui.calendar) == 1,
	      "Enter chooses the selected day and writes it out");
	press_shift_tab(window);
	check(lv_group_get_focused(lv_group_get_default()) == next,
	      "Shift+Tab moves backward through the calendar header");
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == grid,
	      "Tab moves forward from the next-month action");
	press_key(window, KEY_RIGHT);
	check(lv_group_get_focused(lv_group_get_default()) == grid,
	      "Right keeps focus in the month grid");
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == today_summary,
	      "Tab from the month grid enters the summary Today action");
	press_key(window, KEY_TAB);
	check(lv_group_get_focused(lv_group_get_default()) == today_action,
	      "Tab from the summary Today action wraps to the app-bar action");
	press_shift_tab(window);
	check(lv_group_get_focused(lv_group_get_default()) == today_summary,
	      "Shift+Tab returns to the summary Today action");
	press_shift_tab(window);
	check(lv_group_get_focused(lv_group_get_default()) == grid,
	      "Shift+Tab from the summary returns to the month grid");
	check(aux_lv_window_poll(window,300)==0&&
		(today=calendar_find_accessibility_button(today_action,_("Today"))),
		"the app-bar Today button is read by what it does");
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
