/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "drawing.h"
#include <gui/lvgl-material.h>

void pointer_test_draw_grid_layer(lv_layer_t *layer, lv_obj_t *object)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_area_t coords;
	lv_draw_line_dsc_t line;
	int32_t step = aux_m3_dp(48), center_x, center_y;

	if (!layer || !object || step < 8)
		return;
	lv_obj_get_coords(object, &coords);
	center_x = (coords.x1 + coords.x2) / 2;
	center_y = (coords.y1 + coords.y2) / 2;
	lv_draw_line_dsc_init(&line);
	line.color = scheme->outline_variant;
	line.opa = LV_OPA_40;
	line.width = 1;
	for (int32_t x = coords.x1 + step; x < coords.x2; x += step) {
		line.p1 = (lv_point_precise_t){ x, coords.y1 };
		line.p2 = (lv_point_precise_t){ x, coords.y2 };
		lv_draw_line(layer, &line);
	}
	for (int32_t y = coords.y1 + step; y < coords.y2; y += step) {
		line.p1 = (lv_point_precise_t){ coords.x1, y };
		line.p2 = (lv_point_precise_t){ coords.x2, y };
		lv_draw_line(layer, &line);
	}
	line.color = scheme->primary;
	line.opa = LV_OPA_50;
	line.p1 = (lv_point_precise_t){ center_x, coords.y1 };
	line.p2 = (lv_point_precise_t){ center_x, coords.y2 };
	lv_draw_line(layer, &line);
	line.p1 = (lv_point_precise_t){ coords.x1, center_y };
	line.p2 = (lv_point_precise_t){ coords.x2, center_y };
	lv_draw_line(layer, &line);
}

void pointer_test_draw_segment_layer(
	lv_layer_t *layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
	bool down
)
{
	lv_draw_line_dsc_t line;

	if (!layer)
		return;
	lv_draw_line_dsc_init(&line);
	line.width = aux_m3_dp(3) ?: 1;
	line.round_start = line.round_end = 1;
	line.color = lv_palette_main(down ? LV_PALETTE_RED : LV_PALETTE_BLUE);
	line.p1 = (lv_point_precise_t){ x1, y1 };
	line.p2 = (lv_point_precise_t){ x2, y2 };
	lv_draw_line(layer, &line);
}
