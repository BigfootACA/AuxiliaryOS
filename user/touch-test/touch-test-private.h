/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TOUCH_TEST_PRIVATE_H
#define AUXILIARYOS_USER_TOUCH_TEST_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<lvgl.h>
#include<sys/window.h>

/* Touch contacts told apart by slot, and one more for the mouse. */
#define TOUCH_TEST_SLOTS 10U
#define TOUCH_TEST_MOUSE TOUCH_TEST_SLOTS
#define TOUCH_TEST_CONTACTS (TOUCH_TEST_SLOTS+1U)
/* Recent input records; visible strokes live in the raster until cleared. */
#define TOUCH_TEST_POINTS 16384U
#define TOUCH_TEST_TEXT_MAX 128U

typedef struct touch_test_point touch_test_point;
typedef struct touch_test_contact touch_test_contact;
typedef struct touch_test_ui touch_test_ui;

struct touch_test_point{
	int32_t x;
	int32_t y;
	uint8_t contact;
	/* The first point of a stroke, joined to nothing before it. */
	bool start;
};

struct touch_test_contact{
	bool down;
	int32_t x;
	int32_t y;
	uint64_t events;
};

struct touch_test_ui{
	lv_obj_t*screen;
	lv_obj_t*area;
	lv_obj_t*status;
	lv_draw_buf_t*trail;
	touch_test_point*points;
	size_t first;
	size_t count;
	touch_test_contact contacts[TOUCH_TEST_CONTACTS];
	size_t last_contact;
	char text[TOUCH_TEST_TEXT_MAX];
};

extern int touch_test_ui_init(touch_test_ui*ui);
extern void touch_test_ui_destroy(touch_test_ui*ui);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void touch_test_ui_build(lv_obj_t*screen,void*opaque);
extern int touch_test_ui_event(const struct window_event*event,void*opaque);
extern void touch_test_ui_clear(touch_test_ui*ui);
extern size_t touch_test_ui_down(const touch_test_ui*ui);
/* The point index places from the oldest kept. */
extern const touch_test_point*touch_test_ui_point(const touch_test_ui*ui,size_t index);

#endif
