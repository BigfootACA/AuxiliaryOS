/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CLIPBOARD_PRIVATE_H
#define AUXILIARYOS_USER_CLIPBOARD_PRIVATE_H

#include"clipboard-model.h"
#include<gui/lvgl-material.h>
#include<lvgl.h>
#include<sys/window.h>

#define CLIPBOARD_SELECTED_NONE SIZE_MAX
#define CLIPBOARD_SETTING "/gui/clipboard/history"

typedef struct clipboard_ui clipboard_ui;

struct clipboard_ui{
	const char*title;
	lv_obj_t*screen;
	lv_obj_t*status;
	lv_obj_t*list;
	lv_obj_t*use;
	lv_obj_t*edit;
	lv_obj_t*remove;
	lv_obj_t*clear;
	lv_obj_t**items;
	size_t item_count;
	size_t item_capacity;
	size_t selected;
	clipboard_history history;
	char*system_text;
	size_t system_length;
	lv_obj_t*dialog;
	lv_obj_t*dialog_text;
	lv_obj_t*dialog_error;
	size_t edit_index;
};

extern void clipboard_ui_init(clipboard_ui*ui);
extern void clipboard_ui_destroy(clipboard_ui*ui);
extern void clipboard_ui_build(lv_obj_t*screen,void*opaque);
extern int clipboard_ui_event(const struct window_event*event,void*opaque);

#endif
