/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library for org.auxiliaryos.pointer-test.
 * Registers <aux_pointer_pad/> custom LVGL widget with real-time crosshair
 * drawing and native -> JS event emission.
 */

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
	bool active;
	int32_t x;
	int32_t y;
	uint32_t events;
};

static void ptr_draw_cb(lv_event_t *e)
{
	struct ptr_state *st = lv_event_get_user_data(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_obj_t *obj = lv_event_get_target(e);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_area_t coords;
	lv_draw_line_dsc_t line;

	if (!st || !st->active || !layer || !obj)
		return;
	lv_obj_get_coords(obj, &coords);
	lv_draw_line_dsc_init(&line);
	line.color = scheme ? scheme->primary : lv_color_hex(0x4f86f7);
	line.width = 3;
	line.opa = LV_OPA_COVER;
	line.p1.x = coords.x1;
	line.p1.y = st->y;
	line.p2.x = coords.x2;
	line.p2.y = st->y;
	lv_draw_line(layer, &line);
	line.p1.x = st->x;
	line.p1.y = coords.y1;
	line.p2.x = st->x;
	line.p2.y = coords.y2;
	lv_draw_line(layer, &line);
}

static void ptr_input_cb(lv_event_t *e)
{
	struct ptr_state *st = lv_event_get_user_data(e);
	lv_indev_t *indev = lv_indev_active();
	lv_point_t pt;
	char msg[96];

	if (!st || !indev)
		return;
	lv_indev_get_point(indev, &pt);
	st->active = true;
	st->x = pt.x;
	st->y = pt.y;
	st->events++;
	if (st->pad)
		lv_obj_invalidate(st->pad);
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
	snprintf(msg, sizeof(msg), "X=%d  Y=%d  events=%u",
		 (int)pt.x, (int)pt.y, st->events);
	if (st->host.emit_event)
		(void)st->host.emit_event(st->host.ctx, "on_pointer", "pad",
					  "pointer", msg);
}

static void ptr_deleted_cb(lv_event_t *e)
{
	struct ptr_state *st = lv_event_get_user_data(e);

	if (st)
		st->pad = NULL;
}

static lv_obj_t *ptr_create_pad(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct ptr_state *st = opaque;
	lv_obj_t *pad = lv_obj_create(parent);

	(void)tag;
	if (!pad)
		return NULL;
	lv_obj_remove_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(pad, ptr_draw_cb, LV_EVENT_DRAW_POST, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_PRESSING, st);
	lv_obj_add_event_cb(pad, ptr_input_cb, LV_EVENT_PRESSED, st);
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
	if (st) {
		st->active = false;
		st->events = 0;
		if (st->pad)
			lv_obj_invalidate(st->pad);
		if (st->host.request_redraw)
			st->host.request_redraw(st->host.ctx);
	}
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
	if (host->register_widget(host->ctx, "aux_pointer_pad",
				  ptr_create_pad, st) < 0 ||
	    host->register_apis(host->ctx, ptr_apis,
				sizeof(ptr_apis) / sizeof(*ptr_apis),
				st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = ptr_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
