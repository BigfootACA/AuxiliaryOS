/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.pointer-test. */

#include "pointer-test-private.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-app-host.h>
#include <lvgl.h>
#include <stdlib.h>
#include <sys/window.h>

/* The widget is the C application's view and input handling, unchanged. */
struct ptr_state {
	pointer_test_ui ui;
	uint64_t watch;
};

static bool ptr_window_cb(const struct window_event *event, void *opaque)
{
	struct ptr_state *st = opaque;
	struct window_event local;
	lv_area_t coords;

	if (!st || !event || !st->ui.screen || !st->ui.area)
		return false;
	local = *event;
	if (event->type >= WINDOW_EVENT_POINTER_ENTER &&
	    event->type <= WINDOW_EVENT_TOUCH_CANCEL) {
		lv_obj_get_coords(st->ui.area, &coords);
		local.input.local_x -= coords.x1;
		local.input.local_y -= coords.y1;
	}
	if (pointer_test_ui_event(&local, &st->ui) == AUX_LV_APP_EVENT_QUIT) {
		aux_lv_app_request_quit();
		return true;
	}
	return false;
}

static void ptr_deleted_cb(lv_event_t *event)
{
	struct ptr_state *st = lv_event_get_user_data(event);

	st->ui.screen = NULL;
	st->ui.area = NULL;
	st->ui.status = NULL;
}

static lv_obj_t *ptr_create(lv_obj_t *parent, const char *tag, void *opaque)
{
	struct ptr_state *st = opaque;
	lv_obj_t *object;

	(void)tag;
	/* One view per window: the trail buffer belongs to it. */
	if (!st || st->ui.screen || !(object = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(object);
	lv_obj_set_size(object, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(object, ptr_deleted_cb, LV_EVENT_DELETE, st);
	/* A rebuilt view has a new canvas, which needs a new buffer. */
	pointer_test_ui_destroy(&st->ui);
	pointer_test_ui_build(object, &st->ui);
	return object;
}

static void ptr_fini(void *opaque)
{
	struct ptr_state *st = opaque;

	if (!st)
		return;
	pointer_test_ui_destroy(&st->ui);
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
		!host->register_widget || !host->watch_window ||
		!host->unwatch_window) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	pointer_test_ui_init(&st->ui);
	/* Watch first: a widget cannot be unregistered when the watch fails. */
	if (host->watch_window(host->ctx, ptr_window_cb, st, &st->watch) < 0) {
		free(st);
		return -1;
	}
	if (host->register_widget(host->ctx, "aux_pointer_test", ptr_create, st) < 0) {
		(void)host->unwatch_window(host->ctx, st->watch);
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = ptr_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
