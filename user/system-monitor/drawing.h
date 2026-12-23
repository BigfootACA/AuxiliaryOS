/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SYSTEM_MONITOR_DRAWING_H
#define AUXILIARYOS_USER_SYSTEM_MONITOR_DRAWING_H

#include <lvgl.h>
#include <stddef.h>
#include <stdint.h>

#define SYSTEM_MONITOR_HISTORY_POINTS 60U

extern void system_monitor_history_append(
	uint8_t *history, size_t *count, uint8_t value
);
extern void system_monitor_draw_history(
	lv_layer_t *layer, lv_obj_t *object, const uint8_t *history,
	size_t count, lv_color_t color
);

#endif
