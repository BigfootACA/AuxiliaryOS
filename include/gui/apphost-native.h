/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library ABI for AuxiliaryOS XML+JS+CSS apps hosted by
 * apphost. A package declares shared libraries under runtime.nativeLibs in
 * manifest.json; apphost loads each verified library and calls
 * aux_app_native_init() so the library can register script_api functions
 * and custom LVGL XML widgets.
 */

#ifndef AUXILIARYOS_GUI_APPHOST_NATIVE_H
#define AUXILIARYOS_GUI_APPHOST_NATIVE_H

#include <gui/lvgl-xml.h>
#include <lvgl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct script;
struct script_api;

/* A worker returns an optional UTF-8 result owned by the host after return. */
typedef int (*aux_app_native_work_fn)(void *opaque, char **result,
	size_t *length);

#define AUX_APP_NATIVE_ABI_VERSION 1U
#define AUX_APP_NATIVE_INIT_SYMBOL "aux_app_native_init"

/* Makes running work return soon. Called on the UI thread, maybe more than once. */
typedef void (*aux_app_native_stop_fn)(void *opaque);

/* Valid from aux_app_native_init() until the library's fini has returned. */
typedef struct aux_app_native_host {
	uint32_t abi_version;
	const char *package_id;
	const char *activity_id;
	bool system_package;
	void *ctx;
	/* Register a table of script_api functions with per-table opaque data. */
	int (*register_apis)(
		void *ctx, const struct script_api *apis,
		size_t count, void *opaque
	);
	/* Register a custom LVGL XML widget tag factory. */
	int (*register_widget)(
		void *ctx, const char *tag,
		aux_lv_xml_widget_factory factory, void *opaque
	);
	/* Find an XML-created LVGL widget by its name attribute. */
	lv_obj_t *(*find_widget)(void *ctx, const char *name);
	/* Return the current LVGL screen root object. */
	lv_obj_t *(*screen)(void *ctx);
	/* Request an immediate window redraw. */
	void (*request_redraw)(void *ctx);
	/* Enqueue an event for JS listeners registered with ui.on(callback, fn). */
	int (*emit_event)(
		void *ctx, const char *callback, const char *target_name,
		const char *trigger, const char *user_data
	);
	/* Query whether the app holds a declared permission. */
	bool (*has_permission)(void *ctx, const char *permission);
	/*
	 * Duplicate an fd that can be polled and deliver readiness, as
	 * { id, fd, events } with POLL* bits, to a queued JS callback. The next
	 * event comes once that callback has run; one that reads the end of the
	 * file unwatches it. A hangup with nothing left to read comes once.
	 */
	int (*watch_fd)(void *ctx, int fd, uint32_t events,
		const char *callback, void *opaque, uint64_t *id);
	int (*unwatch_fd)(void *ctx, uint64_t id);
	/* Run work off the UI thread and queue its completion on the UI thread. */
	int (*submit_work)(void *ctx, aux_app_native_work_fn work,
		void *opaque, const char *callback, uint64_t *id);
	/*
	 * Register what ends the library's work when the app closes, before its
	 * fini. Without one, closing waits for submitted work to finish.
	 */
	int (*set_stop)(void *ctx, aux_app_native_stop_fn stop, void *opaque);
} aux_app_native_host;

typedef void (*aux_app_native_fini_fn)(void *opaque);
typedef int (*aux_app_native_init_fn)(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
);

#endif
