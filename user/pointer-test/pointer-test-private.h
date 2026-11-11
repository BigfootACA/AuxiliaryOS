/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_POINTER_TEST_PRIVATE_H
#define AUXILIARYOS_USER_POINTER_TEST_PRIVATE_H

#include"pointer-test-model.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

typedef struct pointer_test_ui pointer_test_ui;

struct pointer_test_ui{
	const char*title;
	lv_obj_t*screen;
	lv_obj_t*area;
	lv_obj_t*status;
	lv_draw_buf_t*trail;
	pointer_test_trail model;
};

extern void pointer_test_ui_init(pointer_test_ui*ui);
extern void pointer_test_ui_destroy(pointer_test_ui*ui);
extern void pointer_test_ui_build(lv_obj_t*screen,void*opaque);
extern int pointer_test_ui_event(const struct window_event*event,void*opaque);
extern void pointer_test_ui_clear(pointer_test_ui*ui);

#endif
