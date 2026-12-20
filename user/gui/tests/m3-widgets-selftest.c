/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/lvgl-material.h>
#include <gui/lvgl-window.h>
#include <lvgl.h>
#include "window-fake.h"
#include <stdio.h>
#include <string.h>

static unsigned failures;
static unsigned snackbar_actions;
static unsigned sheet_closes;
static unsigned pull_refreshes;
static window_fake fake;

static void check(bool condition, const char *message)
{
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", message);
}

static void on_snack_action(void *opaque)
{
	(void)opaque;
	snackbar_actions++;
}

static void on_sheet_close(void *opaque)
{
	(void)opaque;
	sheet_closes++;
}

static void on_pull_refresh(lv_obj_t *scrollable, void *opaque)
{
	(void)scrollable;
	(void)opaque;
	pull_refreshes++;
}

static void test_m3_widgets(void)
{
	struct aux_lv_window_create options = {
		.width = 480,
		.height = 800,
		.title = "M3 widgets selftest",
		.ops = &window_fake_ops,
		.ops_opaque = &fake,
	};
	aux_lv_window *window;
	lv_display_t *disp;
	lv_obj_t *screen, *page, *fab, *ext_fab, *bar, *indet, *spin;
	lv_obj_t *snack, *sheet, *content;

	window_fake_init(&fake, 480, 800);
	check(aux_lv_init() == 0, "LVGL initializes for M3 widgets selftest");

	window = aux_lv_window_create(&options);
	check(window != NULL, "m3 fixture creates window");
	if (!window) {
		window_fake_fini(&fake);
		return;
	}
	disp = aux_lv_window_display(window);
	(void)aux_m3_theme_init(disp, SHELL_PREFS_THEME_DARK);
	screen = aux_lv_window_screen(window);
	lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);

	page = aux_m3_page(screen);
	check(page != NULL, "page created");

	fab = aux_m3_fab(page, LV_SYMBOL_PLUS, NULL);
	ext_fab = aux_m3_fab(page, LV_SYMBOL_EDIT, "Compose");
	check(fab != NULL && ext_fab != NULL, "standard and extended FAB created");

	bar = aux_m3_progress_linear(page, 40, 100);
	indet = aux_m3_progress_linear(page, 0, 0);
	spin = aux_m3_progress_circular(page, 32);
	check(bar != NULL && lv_bar_get_value(bar) == 40 &&
	      indet != NULL && spin != NULL,
	      "determinate/indeterminate linear and circular progress created");

	/* Pull-to-refresh attaches and resets cleanly. */
	check(aux_m3_pull_refresh_attach(page, on_pull_refresh, NULL) == 0,
	      "pull-to-refresh attached");
	aux_m3_pull_refresh_finish(page);

	/* Snackbar shows on layer_top, invokes action, and refreshes theme. */
	snack = aux_m3_snackbar_show(disp, "Item deleted", "Undo",
				     on_snack_action, NULL, 5000);
	check(snack != NULL &&
	      lv_obj_get_parent(snack) == lv_display_get_layer_top(disp),
	      "snackbar mounted on layer_top");
	(void)aux_m3_theme_init(disp, SHELL_PREFS_THEME_LIGHT);
	check(lv_obj_is_valid(snack), "snackbar survives light theme refresh");
	lv_obj_send_event(lv_obj_get_child(snack, 1), LV_EVENT_CLICKED, NULL);
	check(snackbar_actions == 1 && !lv_obj_is_valid(snack),
	      "snackbar action fires and dismisses banner");

	/* Bottom sheet opens, reports overlay_open, and dismisses on Back. */
	sheet = aux_m3_sheet_create(screen, "Share", on_sheet_close, NULL);
	content = aux_m3_sheet_content(sheet);
	check(sheet != NULL && content != NULL && aux_m3_overlay_open(disp),
	      "bottom sheet opens and registers as active overlay");
	(void)aux_m3_list_item(content, LV_SYMBOL_COPY, "Copy link", NULL);
	(void)aux_m3_theme_init(disp, SHELL_PREFS_THEME_DARK);
	check(aux_m3_handle_back(disp),
	      "Back dismisses modal bottom sheet");
	check(!aux_m3_overlay_open(disp) && sheet_closes == 1,
	      "bottom sheet closed cleanly and invoked on_close once");

	/* Long-pressing a textarea opens the Copy/Cut/Paste/Clear sheet. */
	{
		lv_obj_t *field = aux_m3_text_field(page, "Memo", "Type");
		lv_obj_t *ta = aux_m3_text_field_input(field);

		lv_textarea_set_text(ta, "hello");
		lv_obj_send_event(ta, LV_EVENT_LONG_PRESSED, NULL);
		check(aux_m3_overlay_open(disp),
		      "long-pressing textarea opens text context sheet");
		check(aux_m3_handle_back(disp) && !aux_m3_overlay_open(disp),
		      "Back closes text context sheet");
	}

	aux_lv_window_destroy(window);
	window_fake_fini(&fake);
}

int main(void)
{
	test_m3_widgets();
	if (failures) {
		printf("gui-m3-widgets-selftest: %u failures\n", failures);
		return 1;
	}
	printf("gui-m3-widgets-selftest: ok\n");
	return 0;
}
