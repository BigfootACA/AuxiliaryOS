/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TERMINAL_VIEW_H
#define AUXILIARYOS_USER_TERMINAL_VIEW_H

#include "terminal-private.h"
#include <lvgl.h>

typedef struct terminal_view terminal_view;

/* Shared terminal grid widget used by the native and XML front ends. */
extern terminal_view *terminal_view_create(
	lv_obj_t *parent, terminal_app *app, uint32_t font_px
);
extern void terminal_view_destroy(terminal_view *view);
extern lv_obj_t *terminal_view_object(terminal_view *view);
extern int terminal_view_set_font(terminal_view *view, uint32_t font_px);
extern int terminal_view_sync(terminal_view *view, bool full);
extern int terminal_view_handle_pointer(
	terminal_view *view, const struct window_event *event
);

#endif
