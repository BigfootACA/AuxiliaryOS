/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The picture widget and model of the built-in image viewer, driven by the view. */

#include <errno.h>
#include <getopt.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <gui/window-client.h>
#include <image-viewer/image-viewer-private.h>
#include <ipcbus.h>
#include <linux/input-event-codes.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most arguments a launch can hold in its 16 KiB. */
#define IMAGE_VIEWER_ARGS_MAX 4096U
/* How far an arrow key pans, at SHELL_PREFS_DPI_DEFAULT. */
#define IMAGE_VIEWER_PAN_STEP 48

struct image_viewer_app_state {
	struct aux_app_native_host host;
	gui_image_viewer viewer;
	image_viewer_canvas canvas;
	uint64_t watch_id;
	bool sync_pending;
};

/* The script reads what it shows with imgv.state once it hears of a change. */
static void image_viewer_sync(void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	state->sync_pending = false;
	image_viewer_canvas_refresh(&state->canvas);
	(void)state->host.emit_event(state->host.ctx,
		"on_viewer_state", "", "value_changed", "");
}

static void image_viewer_schedule(void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	if (state->sync_pending)
		return;
	state->sync_pending = lv_async_call(image_viewer_sync, state) == LV_RESULT_OK;
}

static void image_viewer_dispatch(gui_image_viewer_action action, void *opaque)
{
	struct image_viewer_app_state *state = opaque;
	uint32_t width, height;

	image_viewer_canvas_size(&state->canvas, &width, &height);
	(void)gui_image_viewer_dispatch(&state->viewer, action, width, height);
	image_viewer_schedule(state);
}

static lv_obj_t *image_viewer_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct image_viewer_app_state *state = opaque;
	lv_obj_t *obj;

	(void)tag;
	if (!state || state->canvas.obj ||
	    !(obj = image_viewer_canvas_create(&state->canvas, parent)))
		return NULL;
	lv_obj_set_size(obj, LV_PCT(100), LV_PCT(100));
	lv_obj_set_style_bg_color(obj,
		aux_m3_scheme_current()->surface_container_lowest, 0);
	lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
	image_viewer_schedule(state);
	return obj;
}

/* The window's input, taken where the C program takes it. */
static bool image_viewer_input(const struct window_event *event, void *opaque)
{
	struct image_viewer_app_state *state = opaque;
	gui_image_viewer *viewer = &state->viewer;
	struct window_event pen;
	uint32_t width, height;

	/* A pen pans the picture as a finger does. */
	if (gui_window_event_stylus_input(event, WINDOW_EVENT_TOUCH_DOWN,
		WINDOW_EVENT_TOUCH_MOTION, WINDOW_EVENT_TOUCH_UP, WINDOW_EVENT_TOUCH_CANCEL, &pen))
		event = &pen;
	switch (event->type) {
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		viewer->focused = true;
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_RESET:
		viewer->focused = false;
		viewer->control_pressed = false;
		viewer->shift_pressed = false;
		viewer->alt_pressed = false;
		break;
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		image_viewer_canvas_touch(&state->canvas, event);
		break;
	case WINDOW_EVENT_POINTER_AXIS:
		/* The wheel zooms; the picture does not scroll. */
		if (viewer->open_dialog || !event->input.input_value ||
		    (event->input.input_code != REL_WHEEL &&
		     event->input.input_code != REL_WHEEL_HI_RES))
			break;
		image_viewer_dispatch(event->input.input_value > 0 ?
			GUI_IMAGE_VIEWER_ACTION_ZOOM_IN :
			GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT, state);
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if (event->input.input_type != EV_KEY || !viewer->focused ||
		    viewer->open_dialog)
			break;
		image_viewer_canvas_size(&state->canvas, &width, &height);
		(void)image_viewer_handle_key(viewer, &event->input, width, height,
			aux_m3_dp(IMAGE_VIEWER_PAN_STEP));
		image_viewer_schedule(state);
		return true;
	default:
		break;
	}
	return false;
}

static int image_viewer_number(const char *text, unsigned maximum, unsigned *value)
{
	char *end;
	unsigned long parsed;

	if (!text || !text[0] || text[0] == '-')
		return -1;
	errno = 0;
	parsed = strtoul(text, &end, 10);
	if (errno || end == text || *end || parsed > maximum)
		return -1;
	*value = (unsigned)parsed;
	return 0;
}

/* The command line of the C program, argv[0] first. */
static int image_viewer_command(gui_image_viewer *viewer, int argc, char **argv)
{
	static const struct option options[] = {
		{"display", required_argument, NULL, 'd'},
		{"fit", no_argument, NULL, 'f'},
		{"actual-size", no_argument, NULL, '1'},
		{"zoom", required_argument, NULL, 'z'},
		{"rotate", required_argument, NULL, 'r'},
		{NULL, 0, NULL, 0},
	};
	gui_image_viewer_zoom_mode zoom_mode = GUI_IMAGE_VIEWER_ZOOM_FIT;
	unsigned value, zoom_milli = 1000U, rotation = 0;
	int option;

	optind = 0;
	opterr = 0;
	while ((option = getopt_long(argc, argv, "d:f1z:r:", options, NULL)) != -1)
		switch (option) {
		/* The window is already on the output the launch chose. */
		case 'd':
			break;
		case 'f':
			zoom_mode = GUI_IMAGE_VIEWER_ZOOM_FIT;
			break;
		case '1':
			zoom_mode = GUI_IMAGE_VIEWER_ZOOM_ACTUAL;
			break;
		case 'z':
			if (image_viewer_number(optarg, 3200, &value) < 0 || !value)
				goto invalid;
			zoom_mode = GUI_IMAGE_VIEWER_ZOOM_CUSTOM;
			zoom_milli = value * 10U;
			break;
		case 'r':
			if (image_viewer_number(optarg, 270, &value) < 0 || value % 90U)
				goto invalid;
			rotation = value;
			break;
		default:
			goto invalid;
		}
	if (optind < argc && gui_image_viewer_set_files(viewer,
			(const char *const *)(argv + optind),
			(size_t)(argc - optind), 0) < 0)
		return -1;
	viewer->zoom_mode = zoom_mode;
	viewer->zoom_milli = zoom_milli;
	viewer->rotation = rotation;
	return optind < argc ? gui_image_viewer_load_current(viewer) : 0;
invalid:
	errno = EINVAL;
	return -1;
}

/* What the launch passed; an empty one only brings the window forward. */
static int image_viewer_args(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_app_state *state = script_call_data(script);
	ipcbus_value *array = args[0].value;
	char name[] = "image-viewer";
	char **argv;
	size_t number;
	int argc = 1;

	(void)count;
	(void)result;
	if (ipcbus_value_type(array) != IPCBUS_TYPE_ARRAY ||
	    (number = ipcbus_value_count(array)) > IMAGE_VIEWER_ARGS_MAX) {
		errno = EINVAL;
		return -1;
	}
	if (!number)
		return 0;
	if (!(argv = calloc(number + 2U, sizeof(*argv))))
		return -1;
	argv[0] = name;
	for (size_t index = 0; index < number; index++) {
		const char *text = ipcbus_value_as_string(
			ipcbus_value_at(array, index), NULL);

		if (text && text[0])
			argv[argc++] = (char *)text;
	}
	if (image_viewer_command(&state->viewer, argc, argv) < 0)
		image_viewer_set_operation_error(&state->viewer, "Open image", errno);
	free(argv);
	image_viewer_schedule(state);
	return 0;
}

static int image_viewer_action_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const struct {
		const char *name;
		gui_image_viewer_action action;
	} actions[] = {
		{ "open", GUI_IMAGE_VIEWER_ACTION_OPEN },
		{ "cancel", GUI_IMAGE_VIEWER_ACTION_CANCEL },
		{ "rotate", GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE },
		{ "fit", GUI_IMAGE_VIEWER_ACTION_FIT },
		{ "actual", GUI_IMAGE_VIEWER_ACTION_ACTUAL },
		{ "previous", GUI_IMAGE_VIEWER_ACTION_PREVIOUS },
		{ "next", GUI_IMAGE_VIEWER_ACTION_NEXT },
		{ "zoom_in", GUI_IMAGE_VIEWER_ACTION_ZOOM_IN },
		{ "zoom_out", GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT },
	};
	struct image_viewer_app_state *state = script_call_data(script);
	const char *name = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	for (size_t index = 0; name && index < sizeof(actions) / sizeof(*actions); index++) {
		if (strcmp(name, actions[index].name))
			continue;
		image_viewer_dispatch(actions[index].action, state);
		return 0;
	}
	errno = EINVAL;
	return -1;
}

/* The open dialog was accepted: "" or why the path did not open. */
static int image_viewer_open_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_app_state *state = script_call_data(script);
	gui_image_viewer *viewer = &state->viewer;
	size_t length;
	const char *path = ipcbus_value_as_string(args[0].value, &length);
	const char *error = "";

	(void)count;
	if (!path) {
		errno = EINVAL;
		return -1;
	}
	if (gui_text_edit_set_text(&viewer->prompt, path, length) < 0 ||
	    image_viewer_submit_open(viewer) < 0)
		error = viewer->status[0] ? viewer->status : strerror(errno);
	image_viewer_schedule(state);
	result->value = ipcbus_value_string(error);
	return result->value ? 0 : -1;
}

static int image_viewer_state_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_app_state *state = script_call_data(script);
	gui_image_viewer *viewer = &state->viewer;
	bool loaded = viewer->image.pixels != NULL;
	bool error = viewer->status[0] && viewer->status_code;
	uint32_t width, height;
	char info[96], zoom[16] = "";
	ipcbus_value *map;

	(void)args;
	(void)count;
	image_viewer_info(viewer, info, sizeof(info));
	if (loaded) {
		image_viewer_canvas_size(&state->canvas, &width, &height);
		snprintf(zoom, sizeof(zoom), "%u%%",
			(image_viewer_effective_zoom(viewer, width, height) + 5U) / 10U);
	}
	if (!(map = ipcbus_value_map()))
		return -1;
	if (ipcbus_value_set(map, "title",
			ipcbus_value_string(image_viewer_title(viewer))) < 0 ||
	    ipcbus_value_set(map, "info",
			ipcbus_value_string(error ? viewer->status : info)) < 0 ||
	    ipcbus_value_set(map, "zoom", ipcbus_value_string(zoom)) < 0 ||
	    ipcbus_value_set(map, "prompt", ipcbus_value_string(
			viewer->prompt.text ? viewer->prompt.text : "")) < 0 ||
	    ipcbus_value_set(map, "error", ipcbus_value_bool(error)) < 0 ||
	    ipcbus_value_set(map, "loaded", ipcbus_value_bool(loaded)) < 0 ||
	    ipcbus_value_set(map, "pages",
			ipcbus_value_bool(viewer->path_count > 1U)) < 0 ||
	    ipcbus_value_set(map, "fitted", ipcbus_value_bool(
			viewer->zoom_mode == GUI_IMAGE_VIEWER_ZOOM_FIT)) < 0 ||
	    ipcbus_value_set(map, "dialog",
			ipcbus_value_bool(viewer->open_dialog)) < 0 ||
	    ipcbus_value_set(map, "wide", ipcbus_value_bool(state->canvas.obj &&
			lv_display_get_horizontal_resolution(
				lv_obj_get_display(state->canvas.obj)) >=
			aux_m3_dp(520))) < 0 ||
	    ipcbus_value_set(map, "quit",
			ipcbus_value_bool(viewer->quit_requested)) < 0) {
		ipcbus_value_free(map);
		errno = ENOMEM;
		return -1;
	}
	result->value = map;
	return 0;
}

static const script_api image_viewer_apis[] = {
	{ "imgv.args", "a", '-', image_viewer_args },
	{ "imgv.action", "s", '-', image_viewer_action_api },
	{ "imgv.open", "s", 's', image_viewer_open_api },
	{ "imgv.state", "", 'v', image_viewer_state_api },
};

static void image_viewer_fini(void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
	if (state->sync_pending)
		(void)lv_async_call_cancel(image_viewer_sync, state);
	image_viewer_canvas_release(&state->canvas);
	(void)gui_image_viewer_destroy(&state->viewer);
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
	    !host->register_apis || !host->register_widget ||
	    !host->watch_window || !host->emit_event) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	state->canvas.viewer = &state->viewer;
	state->canvas.changed = image_viewer_schedule;
	state->canvas.action = image_viewer_dispatch;
	state->canvas.opaque = state;
	if (gui_image_viewer_init(&state->viewer,
			gui_image_viewer_posix_backend(), NULL) < 0) {
		free(state);
		return -1;
	}
	if (host->register_widget(host->ctx, "aux_image_view",
			image_viewer_create_widget, state) < 0 ||
	    host->register_apis(host->ctx, image_viewer_apis,
			sizeof(image_viewer_apis) / sizeof(*image_viewer_apis), state) < 0 ||
	    host->watch_window(host->ctx, image_viewer_input, state,
			&state->watch_id) < 0) {
		image_viewer_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = image_viewer_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
