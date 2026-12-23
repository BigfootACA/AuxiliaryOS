/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* XML adapter for the shared terminal model and terminal view component. */

#include "terminal-private.h"
#include "view.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <limits.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TERM_FONT_MIN 8U
#define TERM_FONT_MAX 28U

struct term_state {
	struct aux_app_native_host host;
	terminal_app app;
	terminal_view *view;
	lv_obj_t *object;
	uint32_t font_px;
	uint64_t watch_id;
	uint64_t window_watch_id;
	lv_timer_t *touch_timer;
	bool watch_active;
	bool window_watched;
	bool active;
	bool exit_reported;
	bool pinch_active;
	bool touch_captured;
	bool pointer_captured;
	char **command_argv;
	size_t command_argc;
	char title[GUI_TERMINAL_TITLE_MAX];
	uint32_t pinch_distance;
	uint32_t pinch_font;
};

static uint32_t term_touch_distance(const terminal_app *app)
{
	int64_t dx = app->touch[0].x - app->touch[1].x;
	int64_t dy = app->touch[0].y - app->touch[1].y;
	uint64_t value = (uint64_t)(dx * dx + dy * dy);
	uint64_t root = 0;
	uint64_t bit = UINT64_C(1) << 62;

	while (bit > value)
		bit >>= 2;
	while (bit) {
		if (value >= root + bit) {
			value -= root + bit;
			root = (root >> 1) + bit;
		} else {
			root >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)root;
}

static void term_sync(struct term_state *st, bool full)
{
	if (!st || !st->view)
		return;
	(void)terminal_view_sync(st->view, full);
	if (strcmp(st->title, st->app.title)) {
		strlcpy(st->title, st->app.title, sizeof(st->title));
		if (st->host.emit_event)
			(void)st->host.emit_event(st->host.ctx, "on_term_title", "bar",
				"title", st->title);
	}
	if (st->host.request_redraw)
		st->host.request_redraw(st->host.ctx);
}

static int term_watch(struct term_state *st)
{
	uint32_t events = POLLIN | POLLHUP | POLLERR | POLLNVAL;

	if (!st || st->app.pty_fd < 0 || !st->active || !st->host.watch_fd)
		return 0;
	if (st->app.input_offset < st->app.input_length)
		events |= POLLOUT;
	if (st->watch_active) {
		if (st->host.unwatch_fd(st->host.ctx, st->watch_id) < 0 &&
		    errno != ENOENT)
			return -1;
		st->watch_active = false;
	}
	if (st->host.watch_fd(st->host.ctx, st->app.pty_fd, events,
		"on_term_fd", st, &st->watch_id) < 0)
		return -1;
	st->watch_active = true;
	return 0;
}

static void term_unwatch(struct term_state *st)
{
	if (!st || !st->watch_active)
		return;
	if (st->host.unwatch_fd)
		(void)st->host.unwatch_fd(st->host.ctx, st->watch_id);
	st->watch_active = false;
}

static bool term_touch(
	const struct window_event *event, void *opaque
)
{
	struct term_state *st = opaque;
	lv_area_t area;
	bool two;

	if (!st || !event || !st->object)
		return false;
	if (aux_m3_overlay_open(lv_obj_get_display(st->object))) {
		st->touch_captured = false;
		return false;
	}
	lv_obj_get_coords(st->object, &area);
	if (event->type == WINDOW_EVENT_TOUCH_DOWN &&
	    event->input.local_x >= area.x1 && event->input.local_x <= area.x2 &&
	    event->input.local_y >= area.y1 && event->input.local_y <= area.y2)
		st->touch_captured = true;
	if (!st->touch_captured)
		return false;
	if (terminal_app_touch_event(&st->app, event) < 0)
		return false;
	if (event->type == WINDOW_EVENT_TOUCH_UP && st->app.clipboard &&
		st->host.emit_event)
		(void)st->host.emit_event(st->host.ctx, "on_selection", NULL,
			"selection", st->app.clipboard);
	two = st->app.touch[0].down && st->app.touch[1].down;
	if (two) {
		uint32_t distance = term_touch_distance(&st->app);

		if (!st->pinch_active && distance >= 20U) {
			st->pinch_active = true;
			st->pinch_distance = distance;
			st->pinch_font = st->font_px;
		} else if (st->pinch_active && distance && st->pinch_distance) {
			uint32_t font = (uint32_t)(((uint64_t)st->pinch_font * distance +
				st->pinch_distance / 2U) / st->pinch_distance);

			if (font < TERM_FONT_MIN)
				font = TERM_FONT_MIN;
			if (font > TERM_FONT_MAX)
				font = TERM_FONT_MAX;
			if (font != st->font_px) {
				st->font_px = font;
				(void)terminal_view_set_font(st->view, st->font_px);
			}
		}
	} else if (!st->app.touch[0].down && !st->app.touch[1].down) {
		st->pinch_active = false;
		st->touch_captured = false;
	}
	term_sync(st, true);
	return true;
}

static bool term_focus_in_view(const struct term_state *st)
{
	lv_group_t *group;
	lv_obj_t *focused;

	if (!st || !st->object)
		return false;
	group = lv_group_get_default();
	focused = group ? lv_group_get_focused(group) : NULL;
	for (; focused; focused = lv_obj_get_parent(focused))
		if (focused == st->object)
			return true;
	return false;
}

static bool term_window(const struct window_event *event, void *opaque)
{
	struct term_state *st = opaque;
	lv_area_t area;
	bool inside;

	if (!st || !event || !st->object)
		return false;
	if (event->type == WINDOW_EVENT_TOUCH_DOWN ||
		event->type == WINDOW_EVENT_TOUCH_MOTION ||
		event->type == WINDOW_EVENT_TOUCH_UP ||
		event->type == WINDOW_EVENT_TOUCH_CANCEL)
		return term_touch(event, opaque);
	if (event->type == WINDOW_EVENT_KEYBOARD_FOCUS_IN ||
		event->type == WINDOW_EVENT_KEYBOARD_FOCUS_OUT ||
		event->type == WINDOW_EVENT_KEYBOARD_RESET) {
		if (terminal_app_handle_event(&st->app, event) < 0)
			return false;
		term_sync(st, true);
		return false;
	}
	if (event->type == WINDOW_EVENT_KEYBOARD_KEY) {
		if (!term_focus_in_view(st))
			return false;
		if (terminal_app_handle_event(&st->app, event) < 0)
			return false;
		term_sync(st, true);
		(void)term_watch(st);
		return true;
	}
	if (event->type < WINDOW_EVENT_POINTER_ENTER ||
		event->type > WINDOW_EVENT_POINTER_CANCEL)
		return false;
	lv_obj_get_coords(st->object, &area);
	inside = event->input.local_x >= area.x1 &&
		event->input.local_x <= area.x2 && event->input.local_y >= area.y1 &&
		event->input.local_y <= area.y2;
	if (event->type == WINDOW_EVENT_POINTER_BUTTON && event->input.input_value &&
		inside)
		st->pointer_captured = true;
	if (!st->pointer_captured && !inside &&
		event->type != WINDOW_EVENT_POINTER_ENTER)
		return false;
	if (terminal_app_handle_event(&st->app, event) < 0)
		return false;
	term_sync(st, true);
	(void)term_watch(st);
	if (event->type == WINDOW_EVENT_POINTER_BUTTON &&
		!event->input.input_value)
		st->pointer_captured = false;
	if (event->type == WINDOW_EVENT_POINTER_CANCEL)
		st->pointer_captured = false;
	return true;
}

static int term_service_events(struct term_state *st, short events)
{
	bool was_running;

	if (!st || !st->app.initialized || st->app.pty_fd < 0) {
		errno = ENODEV;
		return -1;
	}
	was_running = st->app.running;
	if (terminal_app_service_pty(&st->app, events) < 0)
		return -1;
	term_sync(st, false);
	if (was_running && !st->app.running && !st->exit_reported) {
		char status[32];

		st->exit_reported = true;
		snprintf(status, sizeof(status), "%d", terminal_app_exit_status(&st->app));
		if (st->host.emit_event)
			(void)st->host.emit_event(st->host.ctx, "on_term_exit",
				"term_view", "exit", status);
	}
	if (!st->app.running) {
		term_unwatch(st);
		return 0;
	}
	return term_watch(st);
}

static void term_touch_tick(lv_timer_t *timer)
{
	struct term_state *st = timer ? lv_timer_get_user_data(timer) : NULL;

	if (!st || !st->app.initialized)
		return;
	if (terminal_app_touch_tick(&st->app, terminal_now_ms()) < 0)
		return;
	if (st->app.dirty) {
		term_sync(st, true);
		st->app.dirty = false;
	}
}

static int term_write(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *text;
	size_t length;

	(void)count;
	(void)result;
	text = ipcbus_value_as_string(args[0].value, &length);
	if (!st || !text)
		return -1;
	if (terminal_app_queue_input(&st->app, text, length) < 0 ||
	    terminal_app_flush_input(&st->app) < 0)
		return -1;
	return term_watch(st);
}

static int term_send_byte(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t value;
	unsigned char byte;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &value) ||
	    value < 0 || value > 255) {
		errno = EINVAL;
		return -1;
	}
	byte = (unsigned char)value;
	if (terminal_app_queue_input(&st->app, &byte, 1) < 0 ||
	    terminal_app_flush_input(&st->app) < 0)
		return -1;
	return term_watch(st);
}

static int term_key(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *name;
	const char *sequence = NULL;
	char generated[2];

	(void)count;
	(void)result;
	name = ipcbus_value_as_string(args[0].value, NULL);
	if (!st || !name)
		return -1;
	if (!strcmp(name, "up"))
		sequence = st->app.screen.application_cursor_keys ? "\033OA" : "\033[A";
	else if (!strcmp(name, "down"))
		sequence = st->app.screen.application_cursor_keys ? "\033OB" : "\033[B";
	else if (!strcmp(name, "right"))
		sequence = st->app.screen.application_cursor_keys ? "\033OC" : "\033[C";
	else if (!strcmp(name, "left"))
		sequence = st->app.screen.application_cursor_keys ? "\033OD" : "\033[D";
	else if (!strcmp(name, "home"))
		sequence = "\033[H";
	else if (!strcmp(name, "end"))
		sequence = "\033[F";
	else if (!strcmp(name, "pageup"))
		sequence = "\033[5~";
	else if (!strcmp(name, "pagedown"))
		sequence = "\033[6~";
	else if (!strcmp(name, "insert"))
		sequence = "\033[2~";
	else if (!strcmp(name, "delete"))
		sequence = "\033[3~";
	else if (!strcmp(name, "escape"))
		sequence = "\033";
	else if (!strcmp(name, "enter"))
		sequence = "\r";
	else if (!strcmp(name, "backspace"))
		sequence = "\177";
	else if (!strcmp(name, "tab"))
		sequence = "\t";
	else if (strlen(name) == 6 && !strncmp(name, "ctrl-", 5)) {
		generated[0] = (char)(name[5] & 0x1f);
		generated[1] = 0;
		sequence = generated;
	}
	if (!sequence) {
		errno = EINVAL;
		return -1;
	}
	if (terminal_app_queue_input(&st->app, sequence, strlen(sequence)) < 0 ||
	    terminal_app_flush_input(&st->app) < 0)
		return -1;
	return term_watch(st);
}

/* Kept for the fw3 XML bridge; the later watch_window API will feed this
 * directly from the app window instead of guessing key names in JavaScript. */
static int term_key_code(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t code, value;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &code) ||
		!ipcbus_value_as_int(args[1].value, &value) || code < 0 ||
		code > UINT16_MAX || value < 0 || value > 2) {
		errno = EINVAL;
		return -1;
	}
	if (terminal_app_key(&st->app, (uint16_t)code, (int32_t)value) < 0)
		return -1;
	term_sync(st, true);
	return term_watch(st);
}

static void term_free_command(struct term_state *st)
{
	if (!st || !st->command_argv)
		return;
	for (size_t index = 0; index < st->command_argc; index++)
		free(st->command_argv[index]);
	free(st->command_argv);
	st->command_argv = NULL;
	st->command_argc = 0;
}

static int term_launch(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const ipcbus_value *list, *options;
	terminal_config config = {
		.backend = &terminal_posix_backend,
		.scrollback_rows = TERMINAL_DEFAULT_SCROLLBACK,
	};
	char **argv = NULL;
	size_t argc;
	int64_t number;

	(void)count;
	(void)result;
	argc = ipcbus_value_count(args[0].value);
	if (!st || !st->object || !st->app.initialized ||
		ipcbus_value_type(args[0].value) != IPCBUS_TYPE_ARRAY ||
		!argc || argc > 128U ||
		ipcbus_value_type(args[1].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	list = args[0].value;
	options = args[1].value;
	argv = calloc(argc + 1U, sizeof(*argv));
	if (!argv)
		return -1;
	for (size_t index = 0; index < argc; index++) {
		const char *text = ipcbus_value_as_string(ipcbus_value_at(list, index),
			NULL);
		size_t length;

		if (!text) {
			errno = EINVAL;
			goto fail;
		}
		length = strlen(text);
		if (!length || length > 4096U) {
			errno = EINVAL;
			goto fail;
		}
		argv[index] = malloc(length + 1U);
		if (!argv[index])
			goto fail;
		memcpy(argv[index], text, length + 1U);
	}
	config.command = argv[0];
	config.arguments = argv;
	config.columns = TERMINAL_DEFAULT_COLUMNS;
	config.rows = TERMINAL_DEFAULT_ROWS;
	if (ipcbus_value_as_int(ipcbus_value_get(options, "columns"), &number)) {
		if (number < 1 || number > TERMINAL_MAX_COLUMNS) {
			errno = EINVAL;
			goto fail;
		}
		config.columns = (size_t)number;
	}
	if (ipcbus_value_as_int(ipcbus_value_get(options, "rows"), &number)) {
		if (number < 1 || number > TERMINAL_MAX_ROWS) {
			errno = EINVAL;
			goto fail;
		}
		config.rows = (size_t)number;
	}
	if (ipcbus_value_as_int(ipcbus_value_get(options, "scrollback"), &number)) {
		if (number < 0 || number > TERMINAL_MAX_SCROLLBACK) {
			errno = EINVAL;
			goto fail;
		}
		config.scrollback_rows = (size_t)number;
	}
	term_unwatch(st);
	if (st->view) {
		terminal_view_destroy(st->view);
		st->view = NULL;
	}
	if (terminal_app_destroy(&st->app) < 0)
		goto fail;
	term_free_command(st);
	if (terminal_app_init_model(&st->app, &config) < 0)
		goto fail;
	st->command_argv = argv;
	st->command_argc = argc;
	st->view = terminal_view_create(st->object, &st->app, st->font_px);
	if (!st->view || terminal_app_start(&st->app, config.columns, config.rows) < 0)
		goto fail_model;
	(void)terminal_view_sync(st->view, true);
	st->exit_reported = false;
	st->active = true;
	strlcpy(st->title, st->app.title, sizeof(st->title));
	if (term_watch(st) < 0)
		goto fail_model;
	return 0;
fail_model:
	terminal_view_destroy(st->view);
	st->view = NULL;
	(void)terminal_app_destroy(&st->app);
	term_free_command(st);
	return -1;
fail:
	if (argv) {
		for (size_t index = 0; index < argc; index++)
			free(argv[index]);
		free(argv);
	}
	return -1;
}

static int term_service(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t events;
	int64_t watch_id;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &events) ||
	    !ipcbus_value_as_int(args[1].value, &watch_id) ||
	    (uint64_t)watch_id != st->watch_id ||
	    events < 0 || events > SHRT_MAX) {
		errno = EINVAL;
		return -1;
	}
	return term_service_events(st, (short)events);
}

static int term_pump(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	return term_service_events(st, POLLIN | POLLOUT);
}

static int term_clear(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!st || terminal_app_feed_output(&st->app, "\033[2J\033[H", 7) < 0)
		return -1;
	term_sync(st, true);
	return 0;
}

static int term_scroll(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t lines;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_int(args[0].value, &lines) ||
	    terminal_app_scroll(&st->app, lines) < 0)
		return -1;
	term_sync(st, true);
	return 0;
}

static int term_font_size(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t delta;

	(void)count;
	if (!st || !ipcbus_value_as_int(args[0].value, &delta)) {
		errno = EINVAL;
		return -1;
	}
	if ((int64_t)st->font_px + delta < TERM_FONT_MIN)
		st->font_px = TERM_FONT_MIN;
	else if ((int64_t)st->font_px + delta > TERM_FONT_MAX)
		st->font_px = TERM_FONT_MAX;
	else
		st->font_px = (uint32_t)((int64_t)st->font_px + delta);
	if (terminal_view_set_font(st->view, st->font_px) < 0)
		return -1;
	term_sync(st, true);
	result->value = ipcbus_value_int(st->font_px);
	return result->value ? 0 : -1;
}

static int term_copy(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	if (!st || terminal_app_copy_selection(&st->app) < 0)
		return -1;
	result->value = ipcbus_value_string(st->app.clipboard ?: "");
	return result->value ? 0 : -1;
}

static int term_paste(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *text;
	size_t length;
	char *framed;
	int rc;

	(void)count;
	(void)result;
	if (!st || !(text = ipcbus_value_as_string(args[0].value, &length)))
		return -1;
	if (st->app.screen.bracketed_paste) {
		if (length > SIZE_MAX - 12U || !(framed = malloc(length + 12U)))
			return -1;
		memcpy(framed, "\033[200~", 6);
		memcpy(framed + 6, text, length);
		memcpy(framed + 6 + length, "\033[201~", 6);
		rc = terminal_app_queue_input(&st->app, framed, length + 12U);
		free(framed);
	} else
		rc = terminal_app_queue_input(&st->app, text, length);
	if (rc < 0 || terminal_app_flush_input(&st->app) < 0)
		return -1;
	return term_watch(st);
}

static int term_search(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *query;
	ipcbus_value *map = NULL;
	int found;

	(void)count;
	if (!st || !(query = ipcbus_value_as_string(args[0].value, NULL)) ||
	    terminal_app_search_begin(&st->app) < 0 ||
	    terminal_app_search_clear(&st->app) < 0 ||
	    (query[0] && terminal_app_search_insert(&st->app, query,
		strlen(query)) < 0))
		return -1;
	/* search_insert already selects the newest match.  Advancing again here
	 * skips it and makes incremental search appear one result behind. */
	found = query[0] ? (st->app.search_match_valid ? 1 : 0) : 0;
	term_sync(st, true);
	map = ipcbus_value_map();
	if (!map || ipcbus_value_set(map, "found", ipcbus_value_bool(found > 0)) < 0 ||
	    ipcbus_value_set(map, "not_found", ipcbus_value_bool(found == 0)) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_search_step(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int found;

	(void)args;
	(void)count;
	if (!st || (found = terminal_app_search_next(&st->app, false)) < 0)
		return -1;
	term_sync(st, true);
	result->value = ipcbus_value_bool(found > 0);
	return result->value ? 0 : -1;
}

static int term_search_previous(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int found;

	(void)args;
	(void)count;
	if (!st || (found = terminal_app_search_next(&st->app, true)) < 0)
		return -1;
	term_sync(st, true);
	result->value = ipcbus_value_bool(found > 0);
	return result->value ? 0 : -1;
}

static int term_search_close(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!st)
		return -1;
	terminal_app_search_close(&st->app);
	term_sync(st, true);
	return 0;
}

static int term_open_serial(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const char *path;
	int64_t speed;

	(void)count;
	(void)result;
	if (!st || !(path = ipcbus_value_as_string(args[0].value, NULL)) ||
	    !ipcbus_value_as_int(args[1].value, &speed) || speed < 1 ||
	    speed > UINT_MAX || !terminal_serial_port_valid(path) ||
	    !terminal_serial_baud_valid((unsigned)speed)) {
		errno = EINVAL;
		return -1;
	}
	term_unwatch(st);
	if (terminal_app_open_serial(&st->app, path, (unsigned)speed) < 0)
		return -1;
	st->exit_reported = false;
	term_sync(st, true);
	return term_watch(st);
}

static int term_serial_defaults(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	terminal_serial_settings settings;
	ipcbus_value *map;

	(void)script;
	(void)args;
	(void)count;
	terminal_serial_settings_load(&settings);
	map = ipcbus_value_map();
	if (!map || ipcbus_value_set(map, "port",
		ipcbus_value_string(settings.port)) < 0 ||
	    ipcbus_value_set(map, "baud",
		ipcbus_value_int((int64_t)settings.speed)) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_serial_save(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	terminal_serial_settings settings;
	const char *port;
	int64_t speed;

	(void)script;
	(void)count;
	(void)result;
	terminal_serial_settings_init(&settings);
	port = ipcbus_value_as_string(args[0].value, NULL);
	if (!port || !ipcbus_value_as_int(args[1].value, &speed) || speed < 1 ||
	    speed > UINT_MAX || !terminal_serial_port_valid(port) ||
	    !terminal_serial_baud_valid((unsigned)speed)) {
		errno = EINVAL;
		return -1;
	}
	strlcpy(settings.port, port, sizeof(settings.port));
	settings.speed = (unsigned)speed;
	return terminal_serial_settings_save(&settings);
}

static int term_serial_ports(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	char (*ports)[TERMINAL_SERIAL_PATH_MAX];
	ipcbus_value *array;
	size_t number;

	(void)script;
	(void)args;
	(void)count;
	ports = calloc(64U, TERMINAL_SERIAL_PATH_MAX);
	array = ipcbus_value_array();
	if (!ports || !array) {
		free(ports);
		ipcbus_value_free(array);
		return -1;
	}
	number = terminal_serial_ports(ports, 64U);
	for (size_t index = 0; index < number; index++) {
		ipcbus_value *value = ipcbus_value_string(ports[index]);

		if (!value || ipcbus_value_append(array, value) < 0) {
			ipcbus_value_free(value);
			ipcbus_value_free(array);
			free(ports);
			return -1;
		}
	}
	free(ports);
	result->value = array;
	return 0;
}

static int term_serial_baud_list(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *array;

	(void)script;
	(void)args;
	(void)count;
	array = ipcbus_value_array();
	if (!array)
		return -1;
	for (size_t index = 0; index < terminal_serial_baud_count; index++) {
		ipcbus_value *value = ipcbus_value_int(terminal_serial_bauds[index]);

		if (!value || ipcbus_value_append(array, value) < 0) {
			ipcbus_value_free(value);
			ipcbus_value_free(array);
			return -1;
		}
	}
	result->value = array;
	return 0;
}

static int term_status(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	ipcbus_value *map = NULL;

	(void)args;
	(void)count;
	if (!st || !(map = ipcbus_value_map()) ||
	    ipcbus_value_set(map, "running", ipcbus_value_bool(st->app.running)) < 0 ||
	    ipcbus_value_set(map, "rows", ipcbus_value_int(st->app.screen.rows)) < 0 ||
	    ipcbus_value_set(map, "columns", ipcbus_value_int(st->app.screen.columns)) < 0 ||
	    ipcbus_value_set(map, "status",
		ipcbus_value_int(terminal_app_exit_status(&st->app))) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int term_active(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool active;

	(void)count;
	(void)result;
	if (!st || !ipcbus_value_as_bool(args[0].value, &active)) {
		errno = EINVAL;
		return -1;
	}
	st->active = active;
	if (!active)
		term_unwatch(st);
	else if (term_watch(st) < 0)
		return -1;
	return 0;
}

static const script_api term_apis[] = {
	{"term.write", "s", '-', term_write},
	{"term.send_byte", "i", '-', term_send_byte},
	{"term.key", "s", '-', term_key},
	{"term.key_code", "ii", '-', term_key_code},
	{"term.launch", "av", '-', term_launch},
	{"term.service", "ii", '-', term_service},
	{"term.pump", "", '-', term_pump},
	{"term.clear", "", '-', term_clear},
	{"term.scroll", "i", '-', term_scroll},
	{"term.font_size", "i", 'i', term_font_size},
	{"term.copy", "", 's', term_copy},
	{"term.paste", "s", '-', term_paste},
	{"term.search", "s", 'v', term_search},
	{"term.search_next", "", 'b', term_search_step},
	{"term.search_previous", "", 'b', term_search_previous},
	{"term.search_close", "", '-', term_search_close},
	{"term.open_serial", "si", '-', term_open_serial},
	{"term.serial_defaults", "", 'v', term_serial_defaults},
	{"term.serial_save", "si", '-', term_serial_save},
	{"term.serial_ports", "", 'v', term_serial_ports},
	{"term.serial_bauds", "", 'v', term_serial_baud_list},
	{"term.status", "", 'v', term_status},
	{"term.active", "b", '-', term_active},
};

static void term_deleted(lv_event_t *event)
{
	struct term_state *st = lv_event_get_user_data(event);

	if (st)
		st->object = NULL;
}

static lv_obj_t *term_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct term_state *st = opaque;
	terminal_config config = {
		.backend = &terminal_posix_backend,
		.command = "/bin/sh",
		.columns = TERMINAL_DEFAULT_COLUMNS,
		.rows = TERMINAL_DEFAULT_ROWS,
		.scrollback_rows = TERMINAL_DEFAULT_SCROLLBACK,
	};
	bool fresh;
	lv_obj_t *object;

	(void)tag;
	if (!st || !parent)
		return NULL;
	fresh = !st->app.initialized;
	if (fresh && terminal_app_init_model(&st->app, &config) < 0)
		return NULL;
	if (fresh)
		st->font_px = 14U;
	if (st->view) {
		terminal_view_destroy(st->view);
		st->view = NULL;
	}
	object = lv_obj_create(parent);
	if (!object) {
		if (fresh)
			(void)terminal_app_destroy(&st->app);
		return NULL;
	}
	lv_obj_set_width(object, LV_PCT(100));
	lv_obj_set_height(object, LV_PCT(100));
	lv_obj_set_flex_grow(object, 1);
	lv_obj_set_style_pad_all(object, 8, 0);
	lv_obj_set_style_border_width(object, 0, 0);
	lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, 0);
	lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
	st->object = object;
	lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
	if (lv_group_get_default())
		lv_group_add_obj(lv_group_get_default(), object);
	st->view = terminal_view_create(object, &st->app, st->font_px);
	if (!st->view || (fresh && terminal_app_start(&st->app, 80U, 24U) < 0)) {
		st->view = NULL;
		st->object = NULL;
		lv_obj_delete(object);
		if (fresh)
			(void)terminal_app_destroy(&st->app);
		return NULL;
	}
	terminal_view_sync(st->view, true);
	strlcpy(st->title, st->app.title, sizeof(st->title));
	st->active = true;
	st->exit_reported = false;
	if (term_watch(st) < 0) {
		terminal_view_destroy(st->view);
		st->view = NULL;
		st->object = NULL;
		if (fresh)
			(void)terminal_app_destroy(&st->app);
		return NULL;
	}
	if (!st->host.watch_window || st->host.watch_window(st->host.ctx, term_window,
		st, &st->window_watch_id) < 0) {
		term_unwatch(st);
		terminal_view_destroy(st->view);
		st->view = NULL;
		st->object = NULL;
		if (fresh)
			(void)terminal_app_destroy(&st->app);
		return NULL;
	}
	st->window_watched = true;
	if (!st->touch_timer)
		st->touch_timer = lv_timer_create(term_touch_tick, 16, st);
	lv_obj_add_event_cb(object, term_deleted, LV_EVENT_DELETE, st);
	return object;
}

static void term_fini(void *opaque)
{
	struct term_state *st = opaque;

	if (!st)
		return;
	term_unwatch(st);
	if (st->window_watched && st->host.unwatch_window)
		(void)st->host.unwatch_window(st->host.ctx, st->window_watch_id);
	st->window_watched = false;
	if (st->touch_timer) {
		lv_timer_delete(st->touch_timer);
		st->touch_timer = NULL;
	}
	terminal_view_destroy(st->view);
	st->view = NULL;
	if (st->app.initialized)
		(void)terminal_app_destroy(&st->app);
	term_free_command(st);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct term_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget || !host->watch_fd ||
		!host->unwatch_fd || !host->watch_window || !host->unwatch_window) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st)
		return -1;
	st->host = *host;
	st->font_px = 14U;
	if (host->register_widget(host->ctx, "aux_terminal", term_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, term_apis,
		sizeof(term_apis) / sizeof(*term_apis), st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = term_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
