/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.pointer-test. */

#include "pointer-test-model.h"
#include "drawing.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <script/script.h>
#include <sys/window.h>
#include <stdio.h>
#include <stdlib.h>

struct ptr_state {
	struct aux_app_native_host host;
	lv_obj_t *pad;
	pointer_test_trail trail;
	uint64_t touch_watch;
	bool touch_active;
};

static void ptr_draw_cb(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);
	lv_layer_t *layer = lv_event_get_layer(event);
	lv_obj_t *obj = lv_event_get_target(event);
	lv_area_t coords;
	const pointer_test_point *previous = NULL;

	if (!st || !layer || !obj)
		return;
	pointer_test_draw_grid_layer(layer, obj);
	lv_obj_get_coords(obj, &coords);
	for (size_t index = 0; index < st->trail.count; index++) {
		const pointer_test_point *point = pointer_test_trail_at(&st->trail, index);

		if (!point)
			continue;
		if (previous && !point->break_before) {
			pointer_test_draw_segment_layer(layer, coords.x1 + previous->x,
				coords.y1 + previous->y, coords.x1 + point->x,
				coords.y1 + point->y, point->down);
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

static bool ptr_touch_cb(const struct window_event *event, void *opaque)
{
	struct ptr_state *st = opaque;
	lv_area_t coords;
	bool source_changed, down, start;
	int32_t x, y;

	if (!st || !st->pad || !event || !WINDOW_EVENT_IS_TOUCH(event->type))
		return false;
	lv_obj_get_coords(st->pad, &coords);
	if (!st->touch_active) {
		if (event->type != WINDOW_EVENT_TOUCH_DOWN || event->input.slot != 0 ||
			event->input.local_x < coords.x1 || event->input.local_x > coords.x2 ||
			event->input.local_y < coords.y1 || event->input.local_y > coords.y2)
			return false;
		st->touch_active = true;
	} else if (event->input.slot != 0 &&
			event->type != WINDOW_EVENT_TOUCH_CANCEL)
		return false;
	if (pointer_test_trail_event(&st->trail, event, &source_changed, &x, &y,
			&down, &start)) {
		x -= coords.x1;
		y -= coords.y1;
		if (x < 0)
			x = 0;
		if (y < 0)
			y = 0;
		if (x >= lv_obj_get_width(st->pad))
			x = lv_obj_get_width(st->pad) - 1;
		if (y >= lv_obj_get_height(st->pad))
			y = lv_obj_get_height(st->pad) - 1;
		pointer_test_trail_add_start(&st->trail, x, y, down, start);
		lv_obj_invalidate(st->pad);
		ptr_emit(st);
	} else if (source_changed) {
		lv_obj_invalidate(st->pad);
		ptr_emit(st);
	}
	if (event->type == WINDOW_EVENT_TOUCH_UP ||
		event->type == WINDOW_EVENT_TOUCH_CANCEL ||
		(event->flags & WINDOW_EVENT_OVERFLOW))
		st->touch_active = false;
	return true;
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
		!host->register_apis || !host->register_widget || !host->watch_touch) {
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
	if (host->watch_touch(host->ctx, ptr_touch_cb, st, &st->touch_watch) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = ptr_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
