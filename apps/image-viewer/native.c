/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The package's window holds the C image viewer's own UI and model. */

#include <errno.h>
#include <getopt.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-app-host.h>
#include <image-viewer/image-viewer-private.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most arguments a launch can hold in its 16 KiB. */
#define IMAGE_VIEWER_ARGS_MAX 4096U

struct image_viewer_app_state {
	struct aux_app_native_host host;
	uint64_t watch_id;
	bool built;
};

/* A rebuild of the view deletes the widget and makes another. */
static void image_viewer_deleted(lv_event_t *event)
{
	struct image_viewer_app_state *state = lv_event_get_user_data(event);

	state->built = false;
}

static lv_obj_t *image_viewer_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct image_viewer_app_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state || state->built || !(box = lv_obj_create(parent)))
		return NULL;
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), LV_PCT(100));
	lv_obj_add_event_cb(box, image_viewer_deleted, LV_EVENT_DELETE, state);
	viewer_build(box, NULL);
	state->built = true;
	return box;
}

/* The window's input, as the C program's event function gets it. */
static bool image_viewer_input(const struct window_event *event, void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	if (state->built && viewer_event(event, NULL) == AUX_LV_APP_EVENT_QUIT)
		(void)state->host.emit_event(state->host.ctx,
			"on_viewer_quit", "", "quit", "");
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
	gui_image_viewer *viewer = viewer_model();
	ipcbus_value *array = args[0].value;
	char name[] = "image-viewer";
	char **argv;
	size_t number;
	int argc = 1;

	(void)count;
	if (!state || !state->built || ipcbus_value_type(array) != IPCBUS_TYPE_ARRAY ||
	    (number = ipcbus_value_count(array)) > IMAGE_VIEWER_ARGS_MAX) {
		errno = EINVAL;
		return -1;
	}
	result->value = ipcbus_value_bool(true);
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
	if (image_viewer_command(viewer, argc, argv) < 0)
		image_viewer_set_operation_error(viewer, "Open image", errno);
	free(argv);
	viewer_sync_now();
	return 0;
}

static const script_api image_viewer_apis[] = {
	{ "imgv.args", "a", 'v', image_viewer_args },
};

static void image_viewer_fini(void *opaque)
{
	struct image_viewer_app_state *state = opaque;

	if (!state)
		return;
	if (state->watch_id && state->host.unwatch_window)
		(void)state->host.unwatch_window(state->host.ctx, state->watch_id);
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
	    !host->register_apis || !host->register_widget ||
	    !host->watch_window || !host->emit_event) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	if (viewer_ui_init(gui_image_viewer_posix_backend(), NULL, 0) < 0) {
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
