/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_POINTER_TEST_DRAWING_H
#define AUXILIARYOS_USER_POINTER_TEST_DRAWING_H

#include "pointer-test-model.h"
#include <lvgl.h>

extern void pointer_test_draw_grid_layer(lv_layer_t *layer, lv_obj_t *object);
extern void pointer_test_draw_segment_layer(
	lv_layer_t *layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
	bool down
);

#endif
