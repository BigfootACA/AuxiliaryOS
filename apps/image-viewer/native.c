/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Image decoding, animation and transforms for the XML viewer widget. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/image.h>
#include <ipcbus.h>
#include <lvgl.h>
#include <script/script.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_VIEWER_PATH_MAX 4096U
#define IMAGE_VIEWER_SIZE 1024U

struct image_viewer_state {
	struct aux_app_native_host host;
	lv_obj_t *box;
	lv_obj_t *image;
	gui_image_animation animation;
	lv_image_dsc_t descriptor;
	lv_timer_t *timer;
	char **paths;
	size_t path_count;
	size_t current;
	uint32_t frame;
	uint32_t passes;
	int zoom_pct;
	int angle_deg;
	int32_t pan_x;
	int32_t pan_y;
	lv_point_t drag;
	bool dragging;
	bool has_image;
};

static uint32_t image_viewer_delay(const struct image_viewer_state *state)
{
	uint32_t delay;

	if (!state || !state->has_image ||
	    state->frame >= state->animation.frame_count)
		return 100U;
	delay = state->animation.frames[state->frame].delay_ms;
	return delay ? delay : 1U;
}

static void image_viewer_apply(struct image_viewer_state *state)
{
	const image_frame *frame;
	size_t bytes;

	if (!state || !state->image || !state->has_image ||
	    state->frame >= state->animation.frame_count)
		return;
	frame = &state->animation.frames[state->frame];
	bytes = (size_t)state->animation.stride * state->animation.height;
	state->descriptor = (lv_image_dsc_t) {
		.header = {
			.magic = LV_IMAGE_HEADER_MAGIC,
			.cf = LV_COLOR_FORMAT_ARGB8888,
			.w = state->animation.width,
			.h = state->animation.height,
			.stride = (uint32_t)state->animation.stride,
		},
		.data_size = (uint32_t)bytes,
		.data = (const uint8_t *)state->animation.pixels + frame->offset,
	};
	lv_image_set_src(state->image, &state->descriptor);
	lv_image_set_scale(state->image, (uint32_t)(state->zoom_pct * 256 / 100));
	lv_image_set_rotation(state->image, state->angle_deg * 10);
	lv_obj_center(state->image);
	lv_obj_set_x(state->image, state->pan_x);
	lv_obj_set_y(state->image, state->pan_y);
	if (state->host.request_redraw)
		state->host.request_redraw(state->host.ctx);
}

static void image_viewer_tick(lv_timer_t *timer)
{
	struct image_viewer_state *state = lv_timer_get_user_data(timer);

	if (!state || !state->has_image || state->animation.frame_count < 2U)
		return;
	if (state->animation.loop_count &&
	    state->frame + 1U == state->animation.frame_count &&
	    state->passes >= state->animation.loop_count) {
		lv_timer_pause(timer);
		return;
	}
	if (++state->frame == state->animation.frame_count) {
		state->frame = 0;
		state->passes++;
	}
	lv_timer_set_period(timer, image_viewer_delay(state));
	image_viewer_apply(state);
}

static void image_viewer_clear(struct image_viewer_state *state)
{
	if (!state)
		return;
	if (state->timer) {
		lv_timer_delete(state->timer);
		state->timer = NULL;
	}
	if (state->image)
		lv_image_set_src(state->image, NULL);
	gui_image_animation_destroy(&state->animation);
	state->has_image = false;
	state->frame = 0;
	state->passes = 1;
}

static int image_viewer_load_current(struct image_viewer_state *state)
{
	gui_image_animation next = { 0 };

	if (!state || state->current >= state->path_count) {
		errno = ENOENT;
		return -1;
	}
	if (gui_image_animation_load(state->paths[state->current], IMAGE_VIEWER_SIZE,
			true, &next) < 0)
		return -1;
	image_viewer_clear(state);
	state->animation = next;
	state->has_image = true;
	state->frame = 0;
	state->passes = 1;
	state->pan_x = state->pan_y = 0;
	image_viewer_apply(state);
	if (state->animation.frame_count > 1U) {
		state->timer = lv_timer_create(image_viewer_tick,
			image_viewer_delay(state), state);
		if (!state->timer) {
			image_viewer_clear(state);
			errno = ENOMEM;
			return -1;
		}
	}
	return 0;
}

/* Navigation keeps looking after a damaged frame, matching the C viewer. */
static int image_viewer_load_any(struct image_viewer_state *state)
{
	size_t first;
	int saved = ENOENT;

	if (!state || !state->path_count) {
		errno = ENOENT;
		return -1;
	}
	first = state->current;
	for (size_t attempt = 0; attempt < state->path_count; attempt++) {
		if (image_viewer_load_current(state) == 0)
			return 0;
		saved = errno ? errno : EIO;
		state->current = (state->current + 1U) % state->path_count;
	}
	state->current = first;
	errno = saved;
	return -1;
}

static void image_viewer_widget_deleted(lv_event_t *event)
{
	struct image_viewer_state *state = lv_event_get_user_data(event);

	if (!state)
		return;
	state->box = NULL;
	state->image = NULL;
}

static void image_viewer_pointer(lv_event_t *event)
{
	struct image_viewer_state *state = lv_event_get_user_data(event);
	lv_indev_t *indev = lv_indev_active();
	lv_point_t point;
	lv_dir_t direction;

	if (!state || !indev)
		return;
	switch (lv_event_get_code(event)) {
	case LV_EVENT_PRESSED:
		lv_indev_get_point(indev, &state->drag);
		state->dragging = true;
		break;
	case LV_EVENT_PRESSING:
		if (!state->dragging)
			break;
		lv_indev_get_point(indev, &point);
		state->pan_x += point.x - state->drag.x;
		state->pan_y += point.y - state->drag.y;
		state->drag = point;
		image_viewer_apply(state);
		break;
	case LV_EVENT_RELEASED:
	case LV_EVENT_PRESS_LOST:
		state->dragging = false;
		break;
	case LV_EVENT_GESTURE:
		direction = lv_indev_get_gesture_dir(indev);
		if (direction == LV_DIR_LEFT && state->path_count > 1U) {
			state->current = (state->current + 1U) % state->path_count;
			(void)image_viewer_load_current(state);
		} else if (direction == LV_DIR_RIGHT && state->path_count > 1U) {
			state->current = state->current ? state->current - 1U :
				state->path_count - 1U;
			(void)image_viewer_load_current(state);
		}
		break;
	default:
		break;
	}
}

static lv_obj_t *image_viewer_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct image_viewer_state *state = opaque;
	lv_obj_t *box;

	(void)tag;
	if (!state)
		return NULL;
	box = lv_obj_create(parent);
	if (!box)
		return NULL;
	state->box = box;
	lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(box, 0, 0);
	lv_obj_set_style_pad_all(box, 0, 0);
	lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
	state->image = lv_image_create(box);
	if (!state->image)
		return box;
	lv_obj_center(state->image);
	lv_obj_add_event_cb(box, image_viewer_pointer, LV_EVENT_ALL, state);
	lv_obj_add_event_cb(box, image_viewer_widget_deleted, LV_EVENT_DELETE, state);
	if (state->has_image)
		image_viewer_apply(state);
	return box;
}

static int image_viewer_snapshot(
	struct image_viewer_state *state, script_value *result
)
{
	ipcbus_value *map;
	const char *path = "";

	if (!state || !(map = ipcbus_value_map())) {
		errno = ENOMEM;
		return -1;
	}
	if (state->current < state->path_count)
		path = state->paths[state->current];
	if (ipcbus_value_set(map, "path", ipcbus_value_string(path)) < 0 ||
	    ipcbus_value_set(map, "width", ipcbus_value_int(
			state->has_image ? state->animation.width : 0)) < 0 ||
	    ipcbus_value_set(map, "height", ipcbus_value_int(
			state->has_image ? state->animation.height : 0)) < 0 ||
	    ipcbus_value_set(map, "frame_count", ipcbus_value_int(
			state->has_image ? state->animation.frame_count : 0)) < 0 ||
	    ipcbus_value_set(map, "frame", ipcbus_value_int(state->frame)) < 0 ||
	    ipcbus_value_set(map, "zoom", ipcbus_value_int(state->zoom_pct)) < 0 ||
	    ipcbus_value_set(map, "rotation", ipcbus_value_int(state->angle_deg)) < 0 ||
	    ipcbus_value_set(map, "pan_x", ipcbus_value_int(state->pan_x)) < 0 ||
	    ipcbus_value_set(map, "pan_y", ipcbus_value_int(state->pan_y)) < 0) {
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
	struct image_viewer_state *state = script_call_data(script);
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	char **paths;

	(void)count;
	if (!state || !path || !path[0] || strlen(path) >= IMAGE_VIEWER_PATH_MAX) {
		errno = EINVAL;
		return -1;
	}
	paths = calloc(1, sizeof(*paths));
	if (!paths || !(paths[0] = strdup(path))) {
		free(paths);
		return -1;
	}
	for (size_t index = 0; index < state->path_count; index++)
		free(state->paths[index]);
	free(state->paths);
	state->paths = paths;
	state->path_count = 1;
	state->current = 0;
	if (image_viewer_load_current(state) < 0)
		return -1;
	return image_viewer_snapshot(state, result);
}

static int image_viewer_set_files(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);
	ipcbus_value *array = args[0].value;
	size_t number;
	char **paths;

	(void)count;
	if (!state || ipcbus_value_type(array) != IPCBUS_TYPE_ARRAY) {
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
		if (!path || !path[0] || strlen(path) >= IMAGE_VIEWER_PATH_MAX) {
			errno = EINVAL;
			goto fail;
		}
		if (!(paths[index] = strdup(path)))
			goto fail;
	}
	for (size_t index = 0; index < state->path_count; index++)
		free(state->paths[index]);
	free(state->paths);
	state->paths = paths;
	state->path_count = number;
	state->current = 0;
	if (number && image_viewer_load_any(state) < 0)
		return -1;
	return image_viewer_snapshot(state, result);
fail:
	for (size_t index = 0; index < number; index++)
		free(paths[index]);
	free(paths);
	return -1;
}

static int image_viewer_navigate(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);
	int64_t delta;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &delta) ||
	    !state->path_count || delta < -INT32_MAX || delta > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	if (delta > 0)
		state->current = (state->current + (size_t)delta) % state->path_count;
	else if (delta < 0) {
		size_t amount = (size_t)(-delta) % state->path_count;
		state->current = (state->current + state->path_count - amount) % state->path_count;
	}
	if (image_viewer_load_any(state) < 0)
		return -1;
	return image_viewer_snapshot(state, result);
}

static int image_viewer_transform(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);
	int64_t zoom, angle;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &zoom) ||
	    !ipcbus_value_as_int(args[1].value, &angle)) {
		errno = EINVAL;
		return -1;
	}
	if (zoom < 1) zoom = 1;
	if (zoom > 3200) zoom = 3200;
	state->zoom_pct = (int)zoom;
	state->angle_deg = (int)(angle % 360);
	if (state->angle_deg < 0) state->angle_deg += 360;
	image_viewer_apply(state);
	return image_viewer_snapshot(state, result);
}

static int image_viewer_pan(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);
	int64_t x, y;

	(void)count;
	if (!state || !ipcbus_value_as_int(args[0].value, &x) ||
	    !ipcbus_value_as_int(args[1].value, &y) || x < INT32_MIN ||
	    x > INT32_MAX || y < INT32_MIN || y > INT32_MAX) {
		errno = EINVAL;
		return -1;
	}
	state->pan_x = (int32_t)x;
	state->pan_y = (int32_t)y;
	image_viewer_apply(state);
	return image_viewer_snapshot(state, result);
}

static int image_viewer_snapshot_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	return image_viewer_snapshot(script_call_data(script), result);
}

static int image_viewer_pause(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!state) {
		errno = ENOENT;
		return -1;
	}
	if (state->timer)
		lv_timer_pause(state->timer);
	return 0;
}

static int image_viewer_resume(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct image_viewer_state *state = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!state) {
		errno = ENOENT;
		return -1;
	}
	if (state->timer)
		lv_timer_resume(state->timer);
	return 0;
}

static const script_api image_viewer_apis[] = {
	{ "imgv.open", "s", 'v', image_viewer_open },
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
	struct image_viewer_state *state = opaque;

	if (!state)
		return;
	image_viewer_clear(state);
	for (size_t index = 0; index < state->path_count; index++)
		free(state->paths[index]);
	free(state->paths);
	free(state);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct image_viewer_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget) {
		errno = EINVAL;
		return -1;
	}
	if (!(state = calloc(1, sizeof(*state))))
		return -1;
	state->host = *host;
	state->zoom_pct = 100;
	state->passes = 1;
	if (host->register_widget(host->ctx, "aux_image_view",
			image_viewer_create_widget, state) < 0 ||
	    host->register_apis(host->ctx, image_viewer_apis,
			sizeof(image_viewer_apis) / sizeof(*image_viewer_apis), state) < 0) {
		image_viewer_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = image_viewer_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
