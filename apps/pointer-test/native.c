/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.pointer-test. */

#include "pointer-test-model.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>

struct ptr_state {
	struct aux_app_native_host host;
	lv_obj_t *pad;
	pointer_test_trail trail;
};

static void ptr_draw_grid(lv_layer_t *layer, lv_obj_t *obj)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_area_t coords;
	lv_draw_line_dsc_t line;
	int32_t step = aux_m3_dp(48), center_x, center_y;

	if (!layer || !obj || step < 8)
		return;
	lv_obj_get_coords(obj, &coords);
	center_x = (coords.x1 + coords.x2) / 2;
	center_y = (coords.y1 + coords.y2) / 2;
	lv_draw_line_dsc_init(&line);
	line.color = scheme->outline_variant;
	line.opa = LV_OPA_40;
	line.width = 1;
	for (int32_t x = coords.x1 + step; x < coords.x2; x += step) {
		line.p1 = (lv_point_precise_t){x, coords.y1};
		line.p2 = (lv_point_precise_t){x, coords.y2};
		lv_draw_line(layer, &line);
	}
	for (int32_t y = coords.y1 + step; y < coords.y2; y += step) {
		line.p1 = (lv_point_precise_t){coords.x1, y};
		line.p2 = (lv_point_precise_t){coords.x2, y};
		lv_draw_line(layer, &line);
	}
	line.color = scheme->primary;
	line.opa = LV_OPA_50;
	line.p1 = (lv_point_precise_t){center_x, coords.y1};
	line.p2 = (lv_point_precise_t){center_x, coords.y2};
	lv_draw_line(layer, &line);
	line.p1 = (lv_point_precise_t){coords.x1, center_y};
	line.p2 = (lv_point_precise_t){coords.x2, center_y};
	lv_draw_line(layer, &line);
}

static void ptr_draw_cb(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_obj_t *obj = lv_event_get_target(event);
	lv_area_t coords;
	lv_draw_line_dsc_t line;
	const pointer_test_point *previous = NULL;

	if (!st || !layer || !obj)
		return;
	ptr_draw_grid(layer, obj);
	lv_obj_get_coords(obj, &coords);
	lv_draw_line_dsc_init(&line);
	line.width = aux_m3_dp(3) ?: 1;
	line.round_start = line.round_end = 1;
	for (size_t index = 0; index < st->trail.count; index++) {
		const pointer_test_point *point = pointer_test_trail_at(&st->trail, index);

		if (!point)
			continue;
		if (previous) {
			line.color = lv_palette_main(point->down ? LV_PALETTE_RED : LV_PALETTE_BLUE);
			line.p1 = (lv_point_precise_t){coords.x1 + previous->x,
				coords.y1 + previous->y};
			line.p2 = (lv_point_precise_t){coords.x1 + point->x,
				coords.y1 + point->y};
			lv_draw_line(layer, &line);
		}
		previous = point;
	}
}

static void ptr_emit(struct ptr_state *st)
{
	char status[POINTER_TEST_TEXT_MAX];

	if (!st->host.emit_event)
		return;
	pointer_test_status(&st->trail, status, sizeof(status));
	(void)st->host.emit_event(st->host.ctx, "on_pointer", "pad", "pointer",
		status);
}

static void ptr_input_cb(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);
	lv_indev_t *indev = lv_indev_active();
	lv_point_t point;
	lv_area_t coords;
	bool down;

	if (!st || !st->pad || !indev)
		return;
	lv_indev_get_point(indev, &point);
	lv_obj_get_coords(st->pad, &coords);
	point.x -= coords.x1;
	point.y -= coords.y1;
	if (point.x < 0)
		point.x = 0;
	if (point.y < 0)
		point.y = 0;
	if (point.x >= lv_obj_get_width(st->pad))
		point.x = lv_obj_get_width(st->pad) - 1;
	if (point.y >= lv_obj_get_height(st->pad))
		point.y = lv_obj_get_height(st->pad) - 1;
	down = lv_event_get_code(event) != LV_EVENT_RELEASED &&
		lv_event_get_code(event) != LV_EVENT_PRESS_LOST;
	if (!st->trail.count)
		pointer_test_trail_source(&st->trail, false, 0, 0, 0, 0, 0);
	pointer_test_trail_add(&st->trail, point.x, point.y, down);
	lv_obj_invalidate(st->pad);
	ptr_emit(st);
}

static void ptr_deleted_cb(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);

	if (st)
		st->pad = NULL;
}

static lv_obj_t *ptr_create_pad(lv_obj_t *parent, const char *tag, void *opaque)
{
	struct ptr_state *st = opaque;
	lv_obj_t *pad;

	(void)tag;
	if (!st || !(pad = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(pad, ptr_draw_cb, LV_EVENT_DRAW_POST, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_PRESSED, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_PRESSING, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_RELEASED, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_PRESS_LOST, st);
	lv_obj_add_event_cb(pad, ptr_deleted_cb, LV_EVENT_DELETE, st);
	st->pad = pad;
	return pad;
}

static int ptr_reset(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct ptr_state *st = script_call_data(s);

	(void)args;
	(void)count;
	(void)result;
	if (!st) {
		errno = EINVAL;
		return -1;
	}
	pointer_test_trail_reset(&st->trail);
	if (st->pad)
		lv_obj_invalidate(st->pad);
	ptr_emit(st);
	return 0;
}

static const script_api ptr_apis[] = {
	{"ptr.reset", "", '-', ptr_reset},
};

static void ptr_fini(void *opaque)
{
	free(opaque);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct ptr_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		!host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	st->host = *host;
	pointer_test_trail_init(&st->trail);
	if (host->register_widget(host->ctx, "aux_pointer_pad", ptr_create_pad, st) < 0 ||
		host->register_apis(host->ctx, ptr_apis,
			sizeof(ptr_apis) / sizeof(*ptr_apis), st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = ptr_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
