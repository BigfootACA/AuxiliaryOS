/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.pointer-test: the drawing area. */

#include "pointer-test-model.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <lvgl.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/window.h>

struct ptr_state {
	struct aux_app_native_host host;
	lv_obj_t *pad;
	lv_obj_t *canvas;
	lv_draw_buf_t *buffer;
	pointer_test_trail trail;
	uint64_t watch;
	/* A status event the script has not read yet: motion need not queue more. */
	bool notified;
};

static void ptr_notify(struct ptr_state *st)
{
	if (!st->notified && st->host.emit_event(st->host.ctx, "on_pointer", "pad",
			"value_changed", NULL) == 0)
		st->notified = true;
}

static void ptr_draw_grid(lv_event_t *event)
{
	lv_layer_t *layer = lv_event_get_layer(event);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_draw_line_dsc_t line;
	lv_area_t coords;
	int32_t step = aux_m3_dp(48), center_x, center_y;

	if (step < 8)
		return;
	lv_obj_get_coords(lv_event_get_target(event), &coords);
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
	line.width = aux_m3_dp(1) ?: 1;
	line.p1 = (lv_point_precise_t){ center_x, coords.y1 };
	line.p2 = (lv_point_precise_t){ center_x, coords.y2 };
	lv_draw_line(layer, &line);
	line.p1 = (lv_point_precise_t){ coords.x1, center_y };
	line.p2 = (lv_point_precise_t){ coords.x2, center_y };
	lv_draw_line(layer, &line);
}

/* The canvas keeps every stroke; only the pixels a new one touches are presented. */
static void ptr_segment(struct ptr_state *st, const pointer_test_point *from,
	int32_t x, int32_t y, bool down)
{
	lv_draw_line_dsc_t line;
	lv_layer_t layer;
	lv_display_t *display;
	lv_area_t bounds, area;
	int32_t margin;
	bool invalidation;

	if (!st->buffer || !st->canvas)
		return;
	lv_canvas_init_layer(st->canvas, &layer);
	lv_draw_line_dsc_init(&line);
	line.width = aux_m3_dp(3) ?: 1;
	line.round_start = line.round_end = 1;
	line.color = lv_palette_main(down ? LV_PALETTE_RED : LV_PALETTE_BLUE);
	line.p1 = (lv_point_precise_t){ from->x, from->y };
	line.p2 = (lv_point_precise_t){ x, y };
	lv_draw_line(&layer, &line);
	display = lv_obj_get_display(st->canvas);
	invalidation = lv_display_is_invalidation_enabled(display);
	lv_display_enable_invalidation(display, false);
	lv_canvas_finish_layer(st->canvas, &layer);
	lv_display_enable_invalidation(display, invalidation);
	margin = line.width / 2 + 2;
	lv_obj_get_coords(st->canvas, &bounds);
	area.x1 = bounds.x1 + LV_MIN(from->x, x) - margin;
	area.y1 = bounds.y1 + LV_MIN(from->y, y) - margin;
	area.x2 = bounds.x1 + LV_MAX(from->x, x) + margin;
	area.y2 = bounds.y1 + LV_MAX(from->y, y) + margin;
	lv_obj_invalidate_area(st->canvas, &area);
}

static void ptr_canvas_ensure(struct ptr_state *st)
{
	lv_draw_buf_t *buffer, *old = st->buffer;
	int32_t width = lv_obj_get_width(st->canvas);
	int32_t height = lv_obj_get_height(st->canvas);

	if (width < 1 || height < 1 || (old && old->header.w == (uint32_t)width &&
			old->header.h == (uint32_t)height))
		return;
	if ((uint64_t)width * height > UINT32_MAX / 4U ||
		!(buffer = lv_draw_buf_create((uint32_t)width, (uint32_t)height,
			LV_COLOR_FORMAT_ARGB8888, LV_STRIDE_AUTO))) {
		fputs("pointer-test: trail buffer allocation failed\n", stderr);
		return;
	}
	lv_draw_buf_clear(buffer, NULL);
	if (old) {
		lv_area_t common = { 0, 0,
			(int32_t)LV_MIN(old->header.w, (uint32_t)width) - 1,
			(int32_t)LV_MIN(old->header.h, (uint32_t)height) - 1 };

		lv_draw_buf_copy(buffer, &common, old, &common);
	}
	st->buffer = buffer;
	lv_canvas_set_draw_buf(st->canvas, buffer);
	if (old)
		lv_draw_buf_destroy(old);
}

static void ptr_canvas_event(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);

	if (lv_event_get_code(event) == LV_EVENT_SIZE_CHANGED) {
		ptr_canvas_ensure(st);
		return;
	}
	st->canvas = NULL;
	st->pad = NULL;
	/* A rebuilt view has a new canvas, which needs a new buffer. */
	if (st->buffer)
		lv_draw_buf_destroy(st->buffer);
	st->buffer = NULL;
}

static bool ptr_window_cb(const struct window_event *event, void *opaque)
{
	struct ptr_state *st = opaque;
	const pointer_test_point *previous;
	struct window_event local;
	lv_area_t coords;
	bool source_changed, down, start;
	int32_t x, y;

	if (!st->canvas || event->type < WINDOW_EVENT_POINTER_ENTER ||
	    event->type > WINDOW_EVENT_TOUCH_CANCEL)
		return false;
	local = *event;
	lv_obj_get_coords(st->canvas, &coords);
	local.input.local_x -= coords.x1;
	local.input.local_y -= coords.y1;
	if (pointer_test_trail_event(&st->trail, &local, &source_changed, &x, &y,
			&down, &start)) {
		if (!start && st->trail.count && (previous =
				pointer_test_trail_at(&st->trail, st->trail.count - 1U)))
			ptr_segment(st, previous, x, y, down);
		pointer_test_trail_add_start(&st->trail, x, y, down, start);
		ptr_notify(st);
	} else if (source_changed) {
		ptr_notify(st);
	}
	/* The buttons over the area still need the event. */
	return false;
}

static lv_obj_t *ptr_create_pad(lv_obj_t *parent, const char *tag, void *opaque)
{
	struct ptr_state *st = opaque;

	(void)tag;
	/* One area per window: the trail buffer belongs to it. */
	if (st->pad || !(st->pad = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(st->pad);
	lv_obj_remove_flag(st->pad, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(st->pad,
		aux_m3_scheme_current()->surface_container_lowest, 0);
	lv_obj_set_style_bg_opa(st->pad, LV_OPA_COVER, 0);
	lv_obj_add_event_cb(st->pad, ptr_draw_grid, LV_EVENT_DRAW_MAIN_END, NULL);
	st->canvas = lv_canvas_create(st->pad);
	lv_obj_set_size(st->canvas, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(st->canvas, ptr_canvas_event, LV_EVENT_SIZE_CHANGED, st);
	lv_obj_add_event_cb(st->canvas, ptr_canvas_event, LV_EVENT_DELETE, st);
	return st->pad;
}

static int ptr_set_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	return item ? ipcbus_value_set(map, key, item) : -1;
}

/* The last sample and its source, for the status line. */
static int ptr_status(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct ptr_state *st = script_call_data(s);
	ipcbus_value *map = ipcbus_value_map();

	(void)args;
	(void)count;
	st->notified = false;
	if (!map || ptr_set_int(map, "known", st->trail.known) < 0 ||
		ptr_set_int(map, "source_known", st->trail.source_known) < 0 ||
		ptr_set_int(map, "down", st->trail.down) < 0 ||
		ptr_set_int(map, "x", st->trail.x) < 0 ||
		ptr_set_int(map, "y", st->trail.y) < 0 ||
		ptr_set_int(map, "kind", st->trail.source_kind) < 0 ||
		ptr_set_int(map, "bus", st->trail.source_bus) < 0 ||
		ptr_set_int(map, "vendor", st->trail.source_vendor) < 0 ||
		ptr_set_int(map, "product", st->trail.source_product) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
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
	pointer_test_trail_reset(&st->trail);
	if (st->buffer)
		lv_draw_buf_clear(st->buffer, NULL);
	if (st->canvas)
		lv_obj_invalidate(st->canvas);
	return 0;
}

static const script_api ptr_apis[] = {
	{"ptr.status", "", 'v', ptr_status},
	{"ptr.reset", "", '-', ptr_reset},
};

static void ptr_fini(void *opaque)
{
	struct ptr_state *st = opaque;

	if (st->buffer)
		lv_draw_buf_destroy(st->buffer);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct ptr_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		!host->register_apis || !host->register_widget || !host->emit_event ||
		!host->watch_window) {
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
	/* A failed load closes the app, so what was registered before it is unused. */
	if (host->watch_window(host->ctx, ptr_window_cb, st, &st->watch) < 0 ||
		host->register_widget(host->ctx, "aux_pointer_pad", ptr_create_pad, st) < 0 ||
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
