/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/gesture.h>
#include <gui/i18n.h>
#include <gui/lvgl-app-host.h>
#include <gui/lvgl-material.h>
#include <gui/lvgl-nav.h>
#include <gui/lvgl-window.h>
#include <errno.h>
#include <getopt.h>
#include <lvgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEMO_WIDTH 480U
#define DEMO_HEIGHT 800U

typedef struct demo_state {
	aux_m3_nav *nav;
	lv_obj_t *screen;
	lv_obj_t *progress_bar;
	lv_obj_t *status_lbl;
	lv_obj_t *pinch_lbl;
	lv_obj_t *pull_page;
	gui_pinch_state pinch;
	double zoom;
	int32_t progress;
	int32_t visits;
	uint32_t activity_state;
	bool guard_armed;
} demo_state;

static demo_state demo;

static const char *activity_name(uint32_t state)
{
	switch (state) {
	case WINDOW_ACTIVITY_CREATED:
		return "CREATED";
	case WINDOW_ACTIVITY_STARTED:
		return "STARTED";
	case WINDOW_ACTIVITY_RESUMED:
		return "RESUMED";
	case WINDOW_ACTIVITY_PAUSED:
		return "PAUSED";
	case WINDOW_ACTIVITY_STOPPED:
		return "STOPPED";
	case WINDOW_ACTIVITY_DESTROYED:
		return "DESTROYED";
	default:
		return "ACTIVE";
	}
}

static void update_status(demo_state *d)
{
	char buf[160];

	if (!d || !d->status_lbl || !lv_obj_is_valid(d->status_lbl))
		return;
	snprintf(buf, sizeof(buf),
		 "Lifecycle: %s · Saved visits: %d · Progress: %d%%",
		 activity_name(d->activity_state), d->visits, d->progress);
	lv_label_set_text(d->status_lbl, buf);
}

static void update_pinch_label(demo_state *d)
{
	char buf[96];

	if (!d || !d->pinch_lbl || !lv_obj_is_valid(d->pinch_lbl))
		return;
	snprintf(buf, sizeof(buf), "Pinch zoom: %d%%",
		 (int)(d->zoom * 100.0 + 0.5));
	lv_label_set_text(d->pinch_lbl, buf);
}

static void on_snackbar_undo(void *opaque)
{
	demo_state *d = opaque;

	if (!d)
		return;
	if (d->progress >= 20)
		d->progress -= 20;
	if (d->progress_bar && lv_obj_is_valid(d->progress_bar))
		lv_bar_set_value(d->progress_bar, d->progress, LV_ANIM_ON);
	update_status(d);
}

static void on_show_snackbar(lv_event_t *event)
{
	demo_state *d = lv_event_get_user_data(event);
	lv_display_t *disp = d && d->screen ? lv_obj_get_display(d->screen) : NULL;

	if (!d)
		return;
	d->progress = (d->progress + 20) % 120;
	if (d->progress > 100)
		d->progress = 0;
	if (d->progress_bar && lv_obj_is_valid(d->progress_bar))
		lv_bar_set_value(d->progress_bar, d->progress, LV_ANIM_ON);
	update_status(d);
	aux_m3_snackbar_show(disp, "Progress updated (+20%)", "Undo",
			     on_snackbar_undo, d, 4000);
}

static void on_sheet_item_clicked(lv_event_t *event)
{
	lv_obj_t *sheet = lv_event_get_user_data(event);
	lv_display_t *disp = sheet ? lv_obj_get_display(sheet) : NULL;

	aux_m3_sheet_close(sheet);
	aux_m3_snackbar_show(disp, "Selected action from Bottom Sheet",
			     NULL, NULL, NULL, 2500);
}

static void on_open_sheet(lv_event_t *event)
{
	demo_state *d = lv_event_get_user_data(event);
	lv_obj_t *sheet, *content, *item;

	if (!d || !d->screen)
		return;
	sheet = aux_m3_sheet_create(d->screen, "Quick Actions", NULL, NULL);
	if (!sheet)
		return;
	content = aux_m3_sheet_content(sheet);
	item = aux_m3_list_item(content, LV_SYMBOL_SAVE, "Save snapshot",
				"Send current state via portal");
	if (item)
		lv_obj_add_event_cb(item, on_sheet_item_clicked,
				    LV_EVENT_CLICKED, sheet);
	item = aux_m3_list_item(content, LV_SYMBOL_COPY, "Copy summary",
				"Copy lifecycle and progress info");
	if (item)
		lv_obj_add_event_cb(item, on_sheet_item_clicked,
				    LV_EVENT_CLICKED, sheet);
	item = aux_m3_list_item(content, LV_SYMBOL_REFRESH, "Reset progress",
				"Return progress indicator to 0%");
	if (item)
		lv_obj_add_event_cb(item, on_sheet_item_clicked,
				    LV_EVENT_CLICKED, sheet);
}

static void on_pull_done_timer(lv_timer_t *timer)
{
	demo_state *d = lv_timer_get_user_data(timer);

	lv_timer_delete(timer);
	if (!d || !d->pull_page || !lv_obj_is_valid(d->pull_page))
		return;
	aux_m3_pull_refresh_finish(d->pull_page);
	aux_m3_snackbar_show(lv_obj_get_display(d->pull_page),
			     "Refreshed via pull gesture",
			     NULL, NULL, NULL, 2500);
}

static void on_pull_refresh(lv_obj_t *scrollable, void *opaque)
{
	demo_state *d = opaque;
	lv_timer_t *t;

	(void)scrollable;
	t = lv_timer_create(on_pull_done_timer, 800, d);
	if (t)
		lv_timer_set_repeat_count(t, 1);
}

static void on_nav_back_clicked(lv_event_t *event)
{
	aux_m3_nav *nav = lv_event_get_user_data(event);

	if (nav)
		(void)aux_m3_nav_pop(nav);
}

static bool protected_on_back(aux_m3_nav *nav, void *opaque)
{
	demo_state *d = opaque;
	lv_display_t *disp;

	(void)nav;
	if (!d || !d->guard_armed)
		return false;
	d->guard_armed = false;
	disp = d->screen ? lv_obj_get_display(d->screen) : NULL;
	aux_m3_snackbar_show(disp, "Custom on_back: press Back again to leave",
			     NULL, NULL, NULL, 2500);
	return true;
}

static lv_obj_t *build_protected_page(
	lv_obj_t *container, aux_m3_nav *nav, void *opaque
)
{
	demo_state *d = opaque;
	lv_obj_t *bar, *back_btn, *page, *card, *btn;

	if (d)
		d->guard_armed = true;
	bar = aux_m3_app_bar(container, LV_SYMBOL_LEFT, "Guarded Page (3/3)");
	back_btn = aux_m3_app_bar_navigation(bar);
	if (back_btn)
		lv_obj_add_event_cb(back_btn, on_nav_back_clicked,
				    LV_EVENT_CLICKED, nav);

	page = aux_m3_page(container);
	card = aux_m3_card(page, AUX_M3_CARD_FILLED);
	lv_obj_set_width(card, LV_PCT(100));
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card, aux_m3_dp(10), 0);
	(void)aux_m3_text(card, AUX_M3_TEXT_TITLE_MEDIUM,
			  "Custom Back Interception");
	{
		lv_obj_t *body = aux_m3_text(
			card, AUX_M3_TEXT_BODY,
			"First Back press is intercepted by on_back(). "
			"Second Back pops cleanly to Page 2."
		);

		lv_obj_set_width(body, LV_PCT(100));
		lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
	}
	btn = aux_m3_button(card, AUX_M3_BUTTON_FILLED, LV_SYMBOL_HOME,
			    "Pop to Root");
	lv_obj_add_event_cb(btn, on_nav_back_clicked, LV_EVENT_CLICKED, nav);
	return page;
}

static void on_push_protected(lv_event_t *event)
{
	demo_state *d = lv_event_get_user_data(event);

	if (!d || !d->nav)
		return;
	(void)aux_m3_nav_push(d->nav, &(aux_m3_nav_page) {
		.id = "protected",
		.build = build_protected_page,
		.on_back = protected_on_back,
		.opaque = d,
	});
}

static lv_obj_t *build_detail_page(
	lv_obj_t *container, aux_m3_nav *nav, void *opaque
)
{
	demo_state *d = opaque;
	lv_obj_t *bar, *back_btn, *page, *card, *list, *item, *btn;

	bar = aux_m3_app_bar(container, LV_SYMBOL_LEFT, "Detail Page (2/3)");
	back_btn = aux_m3_app_bar_navigation(bar);
	if (back_btn)
		lv_obj_add_event_cb(back_btn, on_nav_back_clicked,
				    LV_EVENT_CLICKED, nav);

	page = aux_m3_page(container);
	card = aux_m3_card(page, AUX_M3_CARD_OUTLINED);
	lv_obj_set_width(card, LV_PCT(100));
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card, aux_m3_dp(10), 0);
	(void)aux_m3_text(card, AUX_M3_TEXT_TITLE_MEDIUM,
			  "Navigation Stack Preserves Root");
	{
		lv_obj_t *body = aux_m3_text(
			card, AUX_M3_TEXT_BODY,
			"Lower pages stay mounted (hidden), keeping scroll "
			"offset and text inputs intact on pop."
		);

		lv_obj_set_width(body, LV_PCT(100));
		lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
	}

	list = aux_m3_list(page);
	item = aux_m3_list_item(list, LV_SYMBOL_SETTINGS,
				"Animated transitions",
				"180ms slide + fade via aux_m3_nav");
	(void)aux_m3_list_item_switch(item, aux_m3_nav_is_animated(nav));
	item = aux_m3_list_item(list, LV_SYMBOL_NEXT,
				"Open Guarded Page (3/3)",
				"Demonstrates custom on_back hook");
	(void)aux_m3_list_item_chevron(item);
	lv_obj_add_event_cb(item, on_push_protected, LV_EVENT_CLICKED, d);

	btn = aux_m3_button(page, AUX_M3_BUTTON_TONAL, LV_SYMBOL_LIST,
			    "Open Bottom Sheet");
	lv_obj_add_event_cb(btn, on_open_sheet, LV_EVENT_CLICKED, d);
	return page;
}

static void on_push_detail(lv_event_t *event)
{
	demo_state *d = lv_event_get_user_data(event);

	if (!d || !d->nav)
		return;
	(void)aux_m3_nav_push(d->nav, &(aux_m3_nav_page) {
		.id = "detail",
		.build = build_detail_page,
		.opaque = d,
	});
}

static lv_obj_t *build_home_page(
	lv_obj_t *container, aux_m3_nav *nav, void *opaque
)
{
	demo_state *d = opaque;
	lv_obj_t *bar, *act, *page, *card, *row, *field, *btn, *fab;

	(void)nav;
	bar = aux_m3_app_bar(container, NULL, "Framework Demo");
	act = aux_m3_app_bar_action(bar, LV_SYMBOL_BELL, "Snackbar");
	if (act)
		lv_obj_add_event_cb(act, on_show_snackbar, LV_EVENT_CLICKED, d);
	act = aux_m3_app_bar_action(bar, LV_SYMBOL_LIST, "Bottom Sheet");
	if (act)
		lv_obj_add_event_cb(act, on_open_sheet, LV_EVENT_CLICKED, d);
	act = aux_m3_app_bar_action(bar, LV_SYMBOL_NEXT, "Detail Page");
	if (act)
		lv_obj_add_event_cb(act, on_push_detail, LV_EVENT_CLICKED, d);

	page = aux_m3_page(container);
	d->pull_page = page;
	(void)aux_m3_pull_refresh_attach(page, on_pull_refresh, d);

	/* Lifecycle + Saved-State + Pinch Status Card */
	card = aux_m3_card(page, AUX_M3_CARD_FILLED);
	lv_obj_set_width(card, LV_PCT(100));
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card, aux_m3_dp(6), 0);
	(void)aux_m3_text(card, AUX_M3_TEXT_TITLE_MEDIUM,
			  "Native App Framework");
	d->status_lbl = aux_m3_text(card, AUX_M3_TEXT_BODY_SMALL, "");
	lv_obj_set_width(d->status_lbl, LV_PCT(100));
	lv_label_set_long_mode(d->status_lbl, LV_LABEL_LONG_WRAP);
	d->pinch_lbl = aux_m3_text(card, AUX_M3_TEXT_BODY_SMALL, "");
	aux_m3_text_set_variant(d->pinch_lbl);
	update_status(d);
	update_pinch_label(d);

	/* Progress Indicators Card */
	(void)aux_m3_section(page, "Progress Indicators");
	card = aux_m3_card(page, AUX_M3_CARD_OUTLINED);
	lv_obj_set_width(card, LV_PCT(100));
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card, aux_m3_dp(12), 0);
	d->progress_bar = aux_m3_progress_linear(card, d->progress, 100);
	(void)aux_m3_progress_linear(card, 0, 0);
	row = lv_obj_create(card);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	(void)aux_m3_progress_circular(row, 32);
	btn = aux_m3_button(row, AUX_M3_BUTTON_TONAL, LV_SYMBOL_PLUS,
			    "+20% + Snackbar");
	lv_obj_add_event_cb(btn, on_show_snackbar, LV_EVENT_CLICKED, d);

	/* Text Input + Long-Press Context Sheet */
	(void)aux_m3_section(page, "Text & Overlays");
	card = aux_m3_card(page, AUX_M3_CARD_OUTLINED);
	lv_obj_set_width(card, LV_PCT(100));
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(card, aux_m3_dp(10), 0);
	field = aux_m3_text_field(card, "Long-press for Copy/Cut/Paste",
				  "Type or long-press here...");
	lv_textarea_set_text(aux_m3_text_field_input(field),
			     "AuxiliaryOS M3");
	row = lv_obj_create(card);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_column(row, aux_m3_dp(8), 0);
	lv_obj_set_style_pad_row(row, aux_m3_dp(8), 0);
	btn = aux_m3_button(row, AUX_M3_BUTTON_FILLED, LV_SYMBOL_LIST,
			    "Bottom Sheet");
	lv_obj_add_event_cb(btn, on_open_sheet, LV_EVENT_CLICKED, d);
	btn = aux_m3_button(row, AUX_M3_BUTTON_OUTLINED, LV_SYMBOL_NEXT,
			    "Push Detail Page");
	lv_obj_add_event_cb(btn, on_push_detail, LV_EVENT_CLICKED, d);

	/* FAB Showcase */
	(void)aux_m3_section(page, "Floating Action Buttons");
	row = lv_obj_create(page);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, aux_m3_dp(12), 0);
	fab = aux_m3_fab(row, LV_SYMBOL_PLUS, NULL);
	lv_obj_add_event_cb(fab, on_show_snackbar, LV_EVENT_CLICKED, d);
	fab = aux_m3_fab(row, LV_SYMBOL_EDIT, "Compose");
	lv_obj_add_event_cb(fab, on_open_sheet, LV_EVENT_CLICKED, d);
	return page;
}

static void demo_build(lv_obj_t *screen, void *opaque)
{
	demo_state *d = opaque;

	d->screen = screen;
	lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
	d->nav = aux_m3_nav_create(screen);
	if (!d->nav)
		return;
	(void)aux_m3_nav_push(d->nav, &(aux_m3_nav_page) {
		.id = "home",
		.build = build_home_page,
		.opaque = d,
	});
}

static int demo_event(const struct window_event *event, void *opaque)
{
	demo_state *d = opaque;
	gui_pinch_result res;

	if (gui_pinch_feed(&d->pinch, event, &res)) {
		if (res.phase == GUI_PINCH_UPDATE) {
			d->zoom *= res.delta_scale;
			if (d->zoom < 0.5)
				d->zoom = 0.5;
			if (d->zoom > 3.0)
				d->zoom = 3.0;
			update_pinch_label(d);
		}
		return AUX_LV_APP_EVENT_REDRAW;
	}
	return AUX_LV_APP_EVENT_NONE;
}

static void demo_activity_changed(uint32_t state, void *opaque)
{
	demo_state *d = opaque;

	d->activity_state = state;
	update_status(d);
}

static int demo_save_state(ipcbus_value *map, void *opaque)
{
	demo_state *d = opaque;

	if (ipcbus_value_set(map, "visits", ipcbus_value_int(d->visits)) < 0 ||
	    ipcbus_value_set(map, "progress", ipcbus_value_int(d->progress)) < 0)
		return -1;
	return 0;
}

static void demo_restore_state(const ipcbus_value *map, void *opaque)
{
	demo_state *d = opaque;
	int64_t val = 0;

	if (ipcbus_value_as_int(ipcbus_value_get(map, "visits"), &val) && val > 0)
		d->visits = (int32_t)val;
	if (ipcbus_value_as_int(ipcbus_value_get(map, "progress"), &val) &&
	    val >= 0 && val <= 100)
		d->progress = (int32_t)val;
}

int main(int argc, char **argv)
{
	bool once = false;
	struct aux_lv_app_host host;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--once"))
			once = true;
	}
	gui_pinch_init(&demo.pinch);
	demo.zoom = 1.0;
	demo.progress = 40;
	demo.visits = 1;

	host = (struct aux_lv_app_host) {
		.width = DEMO_WIDTH,
		.height = DEMO_HEIGHT,
		.title = "Framework Demo",
		.application = "org.auxiliaryos.framework-demo",
		.once = once,
		.build = demo_build,
		.event = demo_event,
		.activity_changed = demo_activity_changed,
		.state_schema = 1,
		.save_state = demo_save_state,
		.restore_state = demo_restore_state,
		.opaque = &demo,
	};
	demo.visits++;
	return aux_lv_app_run(&host) < 0 ? 1 : 0;
}
