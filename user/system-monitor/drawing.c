/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "drawing.h"
#include <gui/lvgl-material.h>
#include <string.h>

void system_monitor_history_append(
	uint8_t *history, size_t *count, uint8_t value
)
{
	if (!history || !count)
		return;
	if (*count < SYSTEM_MONITOR_HISTORY_POINTS)
		history[(*count)++] = value;
	else {
		memmove(history, history + 1, SYSTEM_MONITOR_HISTORY_POINTS - 1U);
		history[SYSTEM_MONITOR_HISTORY_POINTS - 1U] = value;
	}
}

void system_monitor_draw_history(
	lv_layer_t *layer, lv_obj_t *object, const uint8_t *history,
	size_t count, lv_color_t color
)
{
	lv_area_t area;
	lv_draw_line_dsc_t line;
	int32_t previous_x = 0, previous_y = 0;

	if (!layer || !object || !history || !count)
		return;
	lv_obj_get_coords(object, &area);
	lv_draw_line_dsc_init(&line);
	line.color = color;
	line.width = aux_m3_dp(2) ?: 1;
	line.round_start = line.round_end = 1;
	for (size_t index = 0; index < count; index++) {
		int32_t x = area.x1 + (int32_t)((int64_t)(area.x2 - area.x1) * index /
			(count > 1U ? count - 1U : 1U));
		int32_t y = area.y2 - (int32_t)((int64_t)(area.y2 - area.y1) * history[index] / 100U);

		if (index) {
			line.p1 = (lv_point_precise_t){ previous_x, previous_y };
			line.p2 = (lv_point_precise_t){ x, y };
			lv_draw_line(layer, &line);
		}
		previous_x = x;
		previous_y = y;
	}
}
