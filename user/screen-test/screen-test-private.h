/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SCREEN_TEST_PRIVATE_H
#define AUXILIARYOS_USER_SCREEN_TEST_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<lvgl.h>
#include<sys/window.h>

typedef enum screen_test_pattern screen_test_pattern;
typedef struct screen_test_ui screen_test_ui;

/* What each step fills the screen with, in the order they come. */
enum screen_test_pattern{
	SCREEN_TEST_RED,
	SCREEN_TEST_GREEN,
	SCREEN_TEST_BLUE,
	SCREEN_TEST_WHITE,
	SCREEN_TEST_BLACK,
	SCREEN_TEST_GRAY,
	SCREEN_TEST_GRADIENT,
	SCREEN_TEST_BARS,
	SCREEN_TEST_GRID,
	SCREEN_TEST_CHECKER,
	SCREEN_TEST_PATTERN_COUNT,
};

struct screen_test_ui{
	lv_obj_t*screen;
	lv_obj_t*area;
	lv_obj_t*hint;
	screen_test_pattern pattern;
};

extern const char*screen_test_pattern_name(screen_test_pattern pattern);
extern void screen_test_ui_init(screen_test_ui*ui);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void screen_test_ui_build(lv_obj_t*screen,void*opaque);
extern int screen_test_ui_event(const struct window_event*event,void*opaque);
/* The next pattern, or false past the last. */
extern bool screen_test_ui_step(screen_test_ui*ui,int direction);

#endif
