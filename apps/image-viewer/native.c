/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge to the complete shared C image-viewer surface. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <image-viewer/image-viewer-private.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

struct image_viewer_app_state {
	struct aux_app_native_host host;
	bool ui_ready;
	uint64_t touch_id;
};

static gui_image_viewer *image_viewer_model(void)
{
	return viewer_model();
}

static lv_obj_t *image_viewer_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct image_viewer_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || !state->ui_ready || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_set_width(box, LV_PCT(100));
	lv_obj_set_height(box, LV_PCT(100));
	viewer_build_surface(box, NULL);
	return box;
}

static int image_viewer_snapshot(
	struct image_viewer_app_state *state, script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	ipcbus_value *map;

	(void)state;
	if (!viewer || !(map = ipcbus_value_map())) {
		errno = ENOMEM;
		return -1;
	}
	if (ipcbus_value_set(map, "path", ipcbus_value_string(viewer->path)) < 0 ||
	    ipcbus_value_set(map, "width", ipcbus_value_int(viewer->image.width)) < 0 ||
	    ipcbus_value_set(map, "height", ipcbus_value_int(viewer->image.height)) < 0 ||
	    ipcbus_value_set(map, "frame_count", ipcbus_value_int(1)) < 0 ||
	    ipcbus_value_set(map, "frame", ipcbus_value_int(0)) < 0 ||
	    ipcbus_value_set(map, "zoom", ipcbus_value_int(viewer->zoom_milli / 10U)) < 0 ||
	    ipcbus_value_set(map, "rotation", ipcbus_value_int(viewer->rotation)) < 0 ||
	    ipcbus_value_set(map, "pan_x", ipcbus_value_int(viewer->pan_x)) < 0 ||
	    ipcbus_value_set(map, "pan_y", ipcbus_value_int(viewer->pan_y)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static int image_viewer_open(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	const char *path = ipcbus_value_as_string(args[0].value, NULL);

	(void)script;
	(void)count;
	if (!viewer || !path || !path[0] || gui_image_viewer_open_path(viewer, path) < 0)
		return -1;
	viewer_sync_now();
	return image_viewer_snapshot(NULL, result);
}

static int image_viewer_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_app_state *state = script_call_data(script);
	int64_t code, value;
	struct window_event event = {
		.version = WINDOW_ABI_VERSION,
		.type = WINDOW_EVENT_KEYBOARD_KEY,
		.window_id = WINDOW_UAPI_ID_AUTO,
		.input = { .input_type = EV_KEY },
	};
	int handled;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &code) ||
		!ipcbus_value_as_int(args[1].value, &value) || code < 0 ||
		code > UINT16_MAX || value < INT32_MIN || value > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	event.input.input_code = (uint16_t)code;
	event.input.input_value = (int32_t)value;
	handled = viewer_event(&event, NULL);
	if (handled < 0)
		return -1;
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
	result->value = ipcbus_value_int(handled);
	return 0;
}

static int image_viewer_set_files(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	ipcbus_value *array = args[0].value;
	size_t number;
	char **paths;
	int rc;

	(void)script;
	(void)count;
	if (!viewer || ipcbus_value_type(array) != IPCBUS_TYPE_ARRAY) {
		errno = EINVAL;
		return -1;
	}
	number = ipcbus_value_count(array);
	if (number > SIZE_MAX / sizeof(*paths)) {
		errno = EOVERFLOW;
		return -1;
	}
	paths = number ? calloc(number, sizeof(*paths)) : NULL;
	if (number && !paths)
		return -1;
	for (size_t index = 0; index < number; index++) {
		const char *path = ipcbus_value_as_string(ipcbus_value_at(array, index), NULL);
		if (!path || !path[0] || path[0] != '/' ||
			strlen(path) >= GUI_IMAGE_VIEWER_PATH_MAX) {
			errno = EINVAL;
			image_viewer_set_operation_error(viewer, "Open image", errno);
			goto fail;
		}
		if (!(paths[index] = strdup(path)))
			goto fail;
	}
	rc = gui_image_viewer_set_files(viewer, (const char *const *)paths, number, 0);
	for (size_t index = 0; index < number; index++)
		free(paths[index]);
	free(paths);
	if (rc < 0 || (number && gui_image_viewer_load_current(viewer) < 0)) {
		viewer_sync_now();
		return -1;
	}
	viewer_sync_now();
	return image_viewer_snapshot(NULL, result);
fail:
	for (size_t index = 0; index < number; index++)
		free(paths[index]);
	free(paths);
	viewer_sync_now();
	return -1;
}

static int image_viewer_navigate(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	int64_t delta;
	gui_image_viewer_action action;
	int64_t amount;

	(void)script;
	(void)count;
	if (!viewer || !ipcbus_value_as_int(args[0].value, &delta) ||
	    delta < -INT32_MAX || delta > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	action = delta < 0 ? GUI_IMAGE_VIEWER_ACTION_PREVIOUS :
		GUI_IMAGE_VIEWER_ACTION_NEXT;
	amount = delta < 0 ? -delta : delta;
	for (int64_t index = 0; index < amount; index++)
		if (gui_image_viewer_dispatch(viewer, action, 1024, 768) < 0)
			return -1;
	viewer_sync_now();
	return image_viewer_snapshot(NULL, result);
}

static int image_viewer_transform(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	int64_t zoom, rotation;

	(void)script;
	(void)count;
	if (!viewer || !ipcbus_value_as_int(args[0].value, &zoom) ||
	    !ipcbus_value_as_int(args[1].value, &rotation)) {
		errno = EINVAL;
		return -1;
	}
	if (zoom < GUI_IMAGE_VIEWER_ZOOM_MIN / 10U) zoom = GUI_IMAGE_VIEWER_ZOOM_MIN / 10U;
	if (zoom > GUI_IMAGE_VIEWER_ZOOM_MAX / 10U) zoom = GUI_IMAGE_VIEWER_ZOOM_MAX / 10U;
	if (gui_image_viewer_set_zoom(viewer, (uint32_t)zoom * 10U, 1024, 768) < 0)
		return -1;
	viewer->rotation = (uint32_t)((rotation % 360 + 360) % 360);
	viewer_sync_now();
	return image_viewer_snapshot(NULL, result);
}

static int image_viewer_pan(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	gui_image_viewer *viewer = image_viewer_model();
	int64_t x, y;

	(void)script;
	(void)count;
	if (!viewer || !ipcbus_value_as_int(args[0].value, &x) ||
	    !ipcbus_value_as_int(args[1].value, &y)) {
		errno = EINVAL;
		return -1;
	}
	if (gui_image_viewer_pan(viewer, x - viewer->pan_x, y - viewer->pan_y,
			1024, 768) < 0)
		return -1;
	viewer_sync_now();
	return image_viewer_snapshot(NULL, result);
}

static int image_viewer_snapshot_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)script;
	(void)args;
	(void)count;
	return image_viewer_snapshot(NULL, result);
}

static int image_viewer_pause(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)script;
	(void)args;
	(void)count;
	(void)result;
	viewer_animation_pause();
	return 0;
}

static int image_viewer_resume(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)script;
	(void)args;
	(void)count;
	(void)result;
	viewer_animation_resume();
	return 0;
}

static bool image_viewer_touch(
	const struct window_event *event, void *opaque
)
{
	struct image_viewer_app_state *state = opaque;

	if (!state || !event)
		return false;
	(void)viewer_event(event, NULL);
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
	return false;
}

static const script_api image_viewer_apis[] = {
	{ "imgv.open", "s", 'v', image_viewer_open },
	{ "imgv.key", "ii", 'v', image_viewer_key },
	{ "imgv.set_files", "a", 'v', image_viewer_set_files },
	{ "imgv.navigate", "i", 'v', image_viewer_navigate },
	{ "imgv.transform", "ii", 'v', image_viewer_transform },
	{ "imgv.pan", "ii", 'v', image_viewer_pan },
	{ "imgv.snapshot", "", 'v', image_viewer_snapshot_api },
	{ "imgv.pause", "", '-', image_viewer_pause },
	{ "imgv.resume", "", '-', image_viewer_resume },
};

static void image_viewer_fini(void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	if (!state)
		return;
	if (state->touch_id && state->host.unwatch_touch)
		(void)state->host.unwatch_touch(state->host.ctx, state->touch_id);
	if (state->ui_ready)
		viewer_ui_destroy();
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct image_viewer_app_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	if (viewer_ui_init(gui_image_viewer_posix_backend(), NULL, 0) < 0)
		goto fail;
	state->ui_ready = true;
	if (
	    host->register_widget(host->ctx, "aux_image_view",
			image_viewer_create_widget, state) < 0 ||
	    host->register_apis(host->ctx, image_viewer_apis,
			sizeof(image_viewer_apis) / sizeof(*image_viewer_apis), state) < 0) {
		goto fail;
	}
	if (!host->watch_touch || host->watch_touch(host->ctx,
			image_viewer_touch, state, &state->touch_id) < 0)
		goto fail;
	if (fini_out)
		*fini_out = image_viewer_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
fail:
	image_viewer_fini(state);
	return -1;
}
