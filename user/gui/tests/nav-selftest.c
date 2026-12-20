/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/lvgl-material.h>
#include <gui/lvgl-nav.h>
#include <gui/lvgl-window.h>
#include <lvgl.h>
#include "window-fake.h"
#include <stdio.h>
#include <string.h>

static unsigned failures;
static window_fake fake;

typedef struct page_trace {
	unsigned builds;
	unsigned enters;
	unsigned leaves;
	unsigned destroys;
	unsigned backs;
	bool consume_back;
} page_trace;

static void check(bool condition, const char *message)
{
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", message);
}

static lv_obj_t *trace_build(
	lv_obj_t *container, aux_m3_nav *nav, void *opaque
)
{
	page_trace *t = opaque;
	lv_obj_t *lbl = lv_label_create(container);

	(void)nav;
	if (t)
		t->builds++;
	lv_label_set_text(lbl, "page");
	return lbl;
}

static void trace_enter(aux_m3_nav *nav, void *opaque)
{
	page_trace *t = opaque;

	(void)nav;
	if (t)
		t->enters++;
}

static void trace_leave(aux_m3_nav *nav, void *opaque)
{
	page_trace *t = opaque;

	(void)nav;
	if (t)
		t->leaves++;
}

static void trace_destroy(aux_m3_nav *nav, void *opaque)
{
	page_trace *t = opaque;

	(void)nav;
	if (t)
		t->destroys++;
}

static bool trace_back(aux_m3_nav *nav, void *opaque)
{
	page_trace *t = opaque;

	(void)nav;
	if (!t)
		return false;
	t->backs++;
	if (t->consume_back) {
		t->consume_back = false;
		return true;
	}
	return false;
}

static void test_nav_stack(void)
{
	struct aux_lv_window_create options = {
		.width = 480,
		.height = 800,
		.title = "Nav selftest",
		.ops = &window_fake_ops,
		.ops_opaque = &fake,
	};
	aux_lv_window *window;
	lv_display_t *disp;
	aux_m3_nav *nav;
	page_trace root = {0}, detail = {0}, editor = {0}, replaced = {0};
	lv_obj_t *root_box;

	window_fake_init(&fake, 480, 800);
	check(aux_lv_init() == 0, "LVGL initializes for nav selftest");

	window = aux_lv_window_create(&options);
	check(window != NULL, "nav fixture creates window");
	if (!window) {
		window_fake_fini(&fake);
		return;
	}
	disp = aux_lv_window_display(window);
	(void)aux_m3_theme_init(disp, SHELL_PREFS_THEME_DARK);

	nav = aux_m3_nav_create(aux_lv_window_screen(window));
	check(nav != NULL, "nav controller created");
	aux_m3_nav_set_animated(nav, false);

	check(aux_m3_nav_push(nav, &(aux_m3_nav_page) {
		.id = "root",
		.build = trace_build,
		.on_enter = trace_enter,
		.on_leave = trace_leave,
		.destroy = trace_destroy,
		.opaque = &root,
	}) == 0, "push root page");
	check(aux_m3_nav_depth(nav) == 1 &&
	      !strcmp(aux_m3_nav_current_id(nav), "root") &&
	      root.builds == 1 && root.enters == 1,
	      "root page active and entered");
	root_box = aux_m3_nav_current_container(nav);

	check(aux_m3_nav_active(disp), "nav reports active on display");
	check(!aux_m3_nav_handle_back(disp),
	      "back on root page does not pop root");

	detail.consume_back = true;
	check(aux_m3_nav_push(nav, &(aux_m3_nav_page) {
		.id = "detail",
		.build = trace_build,
		.on_back = trace_back,
		.on_enter = trace_enter,
		.on_leave = trace_leave,
		.destroy = trace_destroy,
		.opaque = &detail,
	}) == 0, "push detail page");
	check(aux_m3_nav_depth(nav) == 2 && root.leaves == 1 &&
	      lv_obj_has_flag(root_box, LV_OBJ_FLAG_HIDDEN) &&
	      detail.builds == 1 && detail.enters == 1,
	      "detail covers and hides root container");

	/* First Back is intercepted by detail's custom on_back hook. */
	check(aux_m3_nav_handle_back(disp) && aux_m3_nav_depth(nav) == 2 &&
	      detail.backs == 1 && detail.destroys == 0,
	      "custom on_back intercepts first back press");

	/* Push third page and test replace + pop_to_root. */
	check(aux_m3_nav_push(nav, &(aux_m3_nav_page) {
		.id = "editor",
		.build = trace_build,
		.on_enter = trace_enter,
		.on_leave = trace_leave,
		.destroy = trace_destroy,
		.opaque = &editor,
	}) == 0, "push editor page");
	check(aux_m3_nav_replace(nav, &(aux_m3_nav_page) {
		.id = "preview",
		.build = trace_build,
		.on_enter = trace_enter,
		.on_leave = trace_leave,
		.destroy = trace_destroy,
		.opaque = &replaced,
	}) == 0, "replace top page");
	check(aux_m3_nav_depth(nav) == 3 &&
	      !strcmp(aux_m3_nav_current_id(nav), "preview") &&
	      editor.leaves == 1 && editor.destroys == 1 &&
	      replaced.builds == 1 && replaced.enters == 1,
	      "replace destroys old top and activates replacement");

	/* Rebuild preserves stack depth and rebuilds every page. */
	(void)aux_m3_theme_init(disp, SHELL_PREFS_THEME_LIGHT);
	check(aux_m3_nav_rebuild(nav) == 0 && aux_m3_nav_depth(nav) == 3 &&
	      root.builds == 2 && detail.builds == 2 && replaced.builds == 2,
	      "rebuild reconstructs all stacked pages on theme switch");

	/* Pop back one page via display Back dispatch. */
	check(aux_m3_nav_handle_back(disp) && aux_m3_nav_depth(nav) == 2 &&
	      !strcmp(aux_m3_nav_current_id(nav), "detail") &&
	      replaced.destroys == 1 && detail.enters == 2,
	      "back pops preview and re-enters detail");

	/* Pop to root restores root container visibility. */
	check(aux_m3_nav_pop_to_root(nav) == 1 && aux_m3_nav_depth(nav) == 1 &&
	      !strcmp(aux_m3_nav_current_id(nav), "root") &&
	      detail.destroys == 1 && root.enters == 2 &&
	      !lv_obj_has_flag(aux_m3_nav_current_container(nav),
			       LV_OBJ_FLAG_HIDDEN),
	      "pop_to_root reveals root and destroys subpages");

	aux_m3_nav_destroy(nav);
	check(root.destroys == 1 && !aux_m3_nav_active(disp),
	      "destroy cleans root entry and unregisters nav");
	aux_lv_window_destroy(window);
	window_fake_fini(&fake);
}

int main(void)
{
	test_nav_stack();
	if (failures) {
		printf("gui-nav-selftest: %u failures\n", failures);
		return 1;
	}
	printf("gui-nav-selftest: ok\n");
	return 0;
}
