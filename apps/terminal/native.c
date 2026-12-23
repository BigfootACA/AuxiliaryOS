/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* XML adapter: the C terminal's grid as a widget; the bar, Find and dialogs are the XML's. */

#include "ui.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-material.h>
#include <ipcbus.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <unistd.h>

#define TERM_ARGS_MAX 128U
#define TERM_ARG_MAX 4096U

struct term_state {
	struct aux_app_native_host host;
	terminal_ui ui;
	terminal_config config;
	lv_timer_t *timer;
	uint64_t window_watch_id;
	uint64_t pty_watch_id;
	uint64_t child_watch_id;
	uint32_t pty_events;
	int pty_fd;
	pid_t child;
	bool window_watched;
	bool pty_watched;
	bool child_watched;
	bool started;
	/* The command line: the strings, and the vector getopt may reorder. */
	char *strings[TERM_ARGS_MAX + 1U];
	char *argv[TERM_ARGS_MAX + 2U];
	size_t strings_count;
};

static char term_name[] = "terminal";
static char term_shell[] = "/bin/sh";
static char *term_shell_argv[] = {term_shell, NULL};

static void term_unwatch_pty(struct term_state *st)
{
	if (st->pty_watched)
		(void)st->host.unwatch_fd(st->host.ctx, st->pty_watch_id);
	st->pty_watched = false;
}

static void term_unwatch_child(struct term_state *st)
{
	if (st->child_watched)
		(void)st->host.unwatch_fd(st->host.ctx, st->child_watch_id);
	st->child_watched = false;
}

/* The host re-arms a watch by itself; register again only when what is watched changes. */
static int term_watch(struct term_state *st)
{
	terminal_app *app = &st->ui.app;
	uint32_t events = POLLIN | POLLHUP | POLLERR;
	int fd = app->running && !app->pty_eof ? app->pty_fd : -1;
	pid_t child = app->child_running ? app->child : -1;

	if (app->input_offset < app->input_length)
		events |= POLLOUT;
	if (st->pty_watched && (fd != st->pty_fd || events != st->pty_events))
		term_unwatch_pty(st);
	if (!st->pty_watched && fd >= 0) {
		if (st->host.watch_fd(st->host.ctx, fd, events, "on_term_fd", st,
			&st->pty_watch_id) < 0)
			return -1;
		st->pty_watched = true;
		st->pty_fd = fd;
		st->pty_events = events;
	}
	/* The end of the output may come before the child's exit, and reaping needs both. */
	if (st->child_watched && child != st->child)
		term_unwatch_child(st);
	if (!st->child_watched && child > 0) {
		int pidfd = pidfd_open(child, 0);
		int result;

		if (pidfd < 0)
			return -1;
		result = st->host.watch_fd(st->host.ctx, pidfd, POLLIN, "on_term_fd", st,
			&st->child_watch_id);
		close(pidfd);
		if (result < 0)
			return -1;
		st->child_watched = true;
		st->child = child;
	}
	return 0;
}

static void term_wake(struct term_state *st)
{
	if (!st->timer)
		return;
	lv_timer_resume(st->timer);
	lv_timer_ready(st->timer);
}

/* Draws what changed; the timer runs only while a finger or a fling needs it. */
static int term_update(struct term_state *st)
{
	int more = terminal_ui_embed_sync(&st->ui);

	if (st->timer) {
		if (more > 0)
			lv_timer_resume(st->timer);
		else
			lv_timer_pause(st->timer);
	}
	if (more < 0 || (st->started && term_watch(st) < 0))
		return -1;
	return 0;
}

static void term_tick(lv_timer_t *timer)
{
	struct term_state *st = lv_timer_get_user_data(timer);

	(void)term_update(st);
}

static void term_woken(lv_event_t *event)
{
	term_wake(lv_event_get_user_data(event));
}

static bool term_window(const struct window_event *event, void *opaque)
{
	struct term_state *st = opaque;
	bool taken;

	if (!st->ui.view || !st->started)
		return false;
	taken = terminal_ui_embed_input(&st->ui, event);
	(void)term_update(st);
	return taken;
}

static int term_result_string(script_value *result, const char *text)
{
	result->value = ipcbus_value_string(text);
	return result->value ? 0 : -1;
}

static int term_result_bool(script_value *result, bool value)
{
	result->value = ipcbus_value_bool(value);
	return result->value ? 0 : -1;
}

static void term_free_args(struct term_state *st)
{
	for (size_t index = 0; index < st->strings_count; index++)
		free(st->strings[index]);
	st->strings_count = 0;
}

static void term_default_config(struct term_state *st)
{
	st->config = (terminal_config) {
		.backend = &terminal_posix_backend,
		.command = term_shell,
		.arguments = term_shell_argv,
		.scrollback_rows = TERMINAL_DEFAULT_SCROLLBACK,
		.serial_speed = TERMINAL_SERIAL_BAUD_DEFAULT,
	};
}

/* Parses the launch arguments as main() does: what to ask about before term.start(). */
static int term_startup(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	const ipcbus_value *list = args[0].value;
	size_t argc = ipcbus_value_count(list);
	ipcbus_value *map;
	char command[TERM_ARG_MAX] = "";
	bool too_long = false, other_display = false;
	int parsed = 0;

	(void)count;
	if (ipcbus_value_type(list) != IPCBUS_TYPE_ARRAY || argc > TERM_ARGS_MAX) {
		errno = EINVAL;
		return -1;
	}
	if (!st->started) {
		term_free_args(st);
		term_default_config(st);
		st->argv[0] = term_name;
		for (size_t index = 0; index < argc; index++) {
			const char *text = ipcbus_value_as_string(ipcbus_value_at(list, index), NULL);

			if (!text || strlen(text) >= TERM_ARG_MAX) {
				errno = EINVAL;
				return -1;
			}
			if (!(st->strings[index] = strdup(text)))
				return -1;
			st->argv[index + 1U] = st->strings[index];
			st->strings_count = index + 1U;
		}
		st->argv[argc + 1U] = NULL;
		/* No -d: an index the option cannot name. */
		st->config.output = UINT_MAX;
		parsed = terminal_parse_options((int)argc + 1, st->argv, &st->config);
		/* The launcher picks the display; a window cannot move to another. */
		other_display = st->config.output != UINT_MAX &&
			st->config.output != terminal_ui_embed_output(&st->ui);
		st->config.output = terminal_ui_embed_output(&st->ui);
		if (!parsed && st->config.arguments != term_shell_argv)
			for (char *const *at = st->config.arguments; *at; at++) {
				if (command[0])
					(void)strlcat(command, " ", sizeof(command));
				/* What is asked about must be all of what would run. */
				if (strlcat(command, *at, sizeof(command)) >= sizeof(command))
					too_long = true;
			}
	}
	map = ipcbus_value_map();
	if (!map ||
	    ipcbus_value_set(map, "running", ipcbus_value_bool(st->started)) ||
	    ipcbus_value_set(map, "help", ipcbus_value_bool(parsed == 1)) ||
	    ipcbus_value_set(map, "bad_option", ipcbus_value_bool(parsed == -1 || too_long)) ||
	    ipcbus_value_set(map, "other_display", ipcbus_value_bool(other_display)) ||
	    ipcbus_value_set(map, "bad_serial", ipcbus_value_bool(parsed == -2)) ||
	    ipcbus_value_set(map, "command", ipcbus_value_string(command)) ||
	    ipcbus_value_set(map, "serial", ipcbus_value_string(
		!parsed && st->config.serial_port ? st->config.serial_port : ""))) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

/*
 * accept false: the command or port of the launch was declined, so the shell.
 * The result is "", or why nothing started.
 */
static int term_start(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool accept;

	(void)count;
	if (!st->ui.view || !ipcbus_value_as_bool(args[0].value, &accept)) {
		errno = EINVAL;
		return -1;
	}
	if (st->started)
		return term_result_string(result, "");
	if (!accept) {
		st->config.command = term_shell;
		st->config.arguments = term_shell_argv;
		st->config.serial_port = NULL;
	}
	if (terminal_app_init_model(&st->ui.app, &st->config) < 0)
		return term_result_string(result, strerror(errno));
	terminal_ui_embed_model(&st->ui);
	if (terminal_ui_embed_start(&st->ui, !st->config.columns) < 0)
		return term_result_string(result, strerror(errno));
	st->started = true;
	if (term_update(st) < 0)
		return term_result_string(result, strerror(errno));
	return term_result_string(result, "");
}

static int term_attach(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const char *const names[5] = {
		"search_bar", "search_field", "search_text", "search_caret", "search_status",
	};
	static const char *const actions[3] = {"search_prev", "search_next", "search_close"};
	struct term_state *st = script_call_data(script);
	lv_obj_t *search[5], *buttons[3], *bar;

	(void)args;
	(void)count;
	(void)result;
	if (!st->ui.view) {
		errno = ENODEV;
		return -1;
	}
	for (size_t index = 0; index < 5U; index++)
		search[index] = st->host.find_widget(st->host.ctx, names[index]);
	for (size_t index = 0; index < 3U; index++)
		buttons[index] = st->host.find_widget(st->host.ctx, actions[index]);
	bar = st->host.find_widget(st->host.ctx, "bar");
	terminal_ui_embed_chrome(&st->ui, bar ? aux_m3_app_bar_title(bar) : NULL,
		search, buttons);
	for (size_t index = 0; index < 3U; index++)
		if (buttons[index])
			lv_obj_add_event_cb(buttons[index], term_woken, LV_EVENT_CLICKED, st);
	st->ui.app.dirty = st->started;
	term_wake(st);
	return 0;
}

static int term_service(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	terminal_app *app = &st->ui.app;
	int64_t events, id;
	bool was_running;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &events) ||
	    !ipcbus_value_as_int(args[1].value, &id) ||
	    events < 0 || events > SHRT_MAX) {
		errno = EINVAL;
		return -1;
	}
	/* An event already queued for a watch dropped since is not an error. */
	if (st->child_watched && (uint64_t)id == st->child_watch_id)
		events = POLLIN;
	else if (!st->pty_watched || (uint64_t)id != st->pty_watch_id)
		return 0;
	was_running = app->running;
	/* As the C loop: a PTY that cannot be read ends the session, not an event again and again. */
	if (terminal_app_service_pty(app, (short)events) < 0 || term_update(st) < 0) {
		term_unwatch_pty(st);
		term_unwatch_child(st);
		app->running = false;
		st->started = false;
	}
	if (was_running && !app->running && st->host.emit_event)
		(void)st->host.emit_event(st->host.ctx, "on_term_exit", "term_view",
			"exit", NULL);
	return 0;
}

/* The extra keys go the way the keyboard's do, modes and all. */
static int term_send(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const struct {
		const char *name;
		uint16_t code;
		bool control;
	} keys[] = {
		{"ctrl-c", KEY_C, true}, {"ctrl-d", KEY_D, true}, {"tab", KEY_TAB, false},
		{"escape", KEY_ESC, false}, {"up", KEY_UP, false}, {"down", KEY_DOWN, false},
		{"left", KEY_LEFT, false}, {"right", KEY_RIGHT, false},
		{"home", KEY_HOME, false}, {"end", KEY_END, false},
		{"enter", KEY_ENTER, false},
	};
	struct term_state *st = script_call_data(script);
	terminal_app *app = &st->ui.app;
	const char *name = ipcbus_value_as_string(args[0].value, NULL);
	size_t index;
	bool control;
	int sent;

	(void)count;
	(void)result;
	for (index = 0; name && index < sizeof(keys) / sizeof(*keys); index++)
		if (!strcmp(name, keys[index].name))
			break;
	if (!name || index == sizeof(keys) / sizeof(*keys) || !st->started) {
		errno = EINVAL;
		return -1;
	}
	control = app->control;
	if (keys[index].control)
		app->control = true;
	sent = terminal_app_key(app, keys[index].code, 1);
	app->control = control;
	if (sent < 0 || terminal_app_flush_input(app) < 0)
		return -1;
	return term_update(st);
}

static int term_zoom(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	int64_t delta;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &delta) || delta < -64 || delta > 64) {
		errno = EINVAL;
		return -1;
	}
	terminal_ui_embed_zoom(&st->ui, (int)delta);
	return term_update(st);
}

/* True when there was a selection to copy. */
static int term_copy(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool selected = st->started && st->ui.app.selection_valid;

	(void)args;
	(void)count;
	/* The sync says a refused clipboard; an idle terminal has none coming. */
	if (selected && (terminal_app_copy_selection(&st->ui.app) < 0 || term_update(st) < 0))
		return -1;
	return term_result_bool(result, selected);
}

static int term_paste(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	terminal_app *app = &st->ui.app;

	(void)args;
	(void)count;
	(void)result;
	if (!st->started) {
		errno = ENODEV;
		return -1;
	}
	(void)terminal_app_scroll(app, -(int64_t)app->view_offset);
	if (terminal_app_paste(app) < 0 || terminal_app_flush_input(app) < 0)
		return -1;
	return term_update(st);
}

static int term_find(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!st->started)
		return 0;
	if (st->ui.app.search_active)
		terminal_app_search_close(&st->ui.app);
	else if (terminal_app_search_begin(&st->ui.app) < 0)
		return -1;
	return term_update(st);
}

/* The saved port and speed, the ports found and the speeds there are. */
static int term_serial_info(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	terminal_serial_settings settings;
	char (*ports)[TERMINAL_SERIAL_PATH_MAX] = calloc(32U, TERMINAL_SERIAL_PATH_MAX);
	ipcbus_value *map = ipcbus_value_map();
	ipcbus_value *bauds = ipcbus_value_array();
	char found[512] = "";
	char text[16];
	size_t number;

	(void)script;
	(void)args;
	(void)count;
	if (!ports || !map || !bauds)
		goto fail;
	terminal_serial_settings_load(&settings);
	number = terminal_serial_ports(ports, 32U);
	for (size_t index = 0; index < number; index++) {
		if (found[0])
			(void)strlcat(found, ", ", sizeof(found));
		(void)strlcat(found, ports[index], sizeof(found));
	}
	for (size_t index = 0; index < terminal_serial_baud_count; index++) {
		ipcbus_value *value;

		snprintf(text, sizeof(text), "%u", terminal_serial_bauds[index]);
		value = ipcbus_value_string(text);
		if (!value || ipcbus_value_append(bauds, value))
			goto fail;
	}
	snprintf(text, sizeof(text), "%u", settings.speed);
	if (ipcbus_value_set(map, "port", ipcbus_value_string(settings.port)) ||
	    ipcbus_value_set(map, "baud", ipcbus_value_string(text)) ||
	    ipcbus_value_set(map, "found", ipcbus_value_string(found)))
		goto fail;
	if (ipcbus_value_set(map, "bauds", bauds)) {
		bauds = NULL;
		goto fail;
	}
	free(ports);
	result->value = map;
	return 0;
fail:
	free(ports);
	ipcbus_value_free(map);
	ipcbus_value_free(bauds);
	return -1;
}

/* The dialog's Connect: saves the choice as the C dialog does; "" or why it failed. */
static int term_open_serial(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	terminal_serial_settings settings;
	const char *path = ipcbus_value_as_string(args[0].value, NULL);
	const char *speed = ipcbus_value_as_string(args[1].value, NULL);
	int failed = 0;

	(void)count;
	terminal_serial_settings_init(&settings);
	if (!st->started || !path || !speed || !terminal_serial_port_valid(path) ||
	    !terminal_serial_baud_valid((unsigned)strtoul(speed, NULL, 10)))
		return term_result_string(result, strerror(EINVAL));
	strlcpy(settings.port, path, sizeof(settings.port));
	settings.speed = (unsigned)strtoul(speed, NULL, 10);
	(void)terminal_serial_settings_save(&settings);
	term_unwatch_pty(st);
	term_unwatch_child(st);
	if (terminal_app_open_serial(&st->ui.app, settings.port, settings.speed) < 0)
		failed = errno;
	if (term_update(st) < 0 && !failed)
		failed = errno;
	return term_result_string(result, failed ? strerror(failed) : "");
}

/* True when Back put the keyboard or Find away; otherwise it is the host's. */
static int term_back(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool taken = terminal_ui_embed_back(&st->ui);

	(void)args;
	(void)count;
	if (taken)
		(void)term_update(st);
	return term_result_bool(result, taken);
}

static int term_hidden(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct term_state *st = script_call_data(script);
	bool hidden;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_bool(args[0].value, &hidden)) {
		errno = EINVAL;
		return -1;
	}
	if (!st->ui.view)
		return 0;
	if (hidden)
		terminal_ui_embed_hide(&st->ui);
	else
		terminal_ui_embed_show(&st->ui);
	return term_update(st);
}

static const script_api term_apis[] = {
	{"term.startup", "a", 'v', term_startup},
	{"term.start", "b", 's', term_start},
	{"term.attach", "", '-', term_attach},
	{"term.service", "ii", '-', term_service},
	{"term.send", "s", '-', term_send},
	{"term.zoom", "i", '-', term_zoom},
	{"term.copy", "", 'b', term_copy},
	{"term.paste", "", '-', term_paste},
	{"term.find", "", '-', term_find},
	{"term.serial_info", "", 'v', term_serial_info},
	{"term.open_serial", "ss", 's', term_open_serial},
	{"term.back", "", 'b', term_back},
	{"term.hidden", "b", '-', term_hidden},
};

static lv_obj_t *term_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct term_state *st = opaque;
	lv_obj_t *view;

	(void)tag;
	if (!st->ui.app.initialized) {
		term_default_config(st);
		if (terminal_app_init_model(&st->ui.app, &st->config) < 0)
			return NULL;
	}
	if (!(view = terminal_ui_embed(&st->ui, parent)))
		return NULL;
	terminal_ui_embed_model(&st->ui);
	lv_obj_add_event_cb(view, term_woken, LV_EVENT_SIZE_CHANGED, st);
	/* Watches outlive a rebuild of the views; a second one would double every key. */
	if (!st->window_watched) {
		if (st->host.watch_window(st->host.ctx, term_window, st,
			&st->window_watch_id) < 0) {
			lv_obj_delete(view);
			return NULL;
		}
		st->window_watched = true;
	}
	if (!st->timer) {
		st->timer = lv_timer_create(term_tick, 16, st);
		if (st->timer)
			lv_timer_pause(st->timer);
	}
	return view;
}

static void term_fini(void *opaque)
{
	struct term_state *st = opaque;

	term_unwatch_pty(st);
	term_unwatch_child(st);
	if (st->window_watched)
		(void)st->host.unwatch_window(st->host.ctx, st->window_watch_id);
	if (st->timer)
		lv_timer_delete(st->timer);
	terminal_ui_embed_release(&st->ui);
	if (st->ui.app.initialized)
		(void)terminal_app_destroy(&st->ui.app);
	term_free_args(st);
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
	    !host->register_apis || !host->register_widget || !host->find_widget ||
	    !host->watch_fd || !host->unwatch_fd || !host->watch_window ||
	    !host->unwatch_window) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st)
		return -1;
	st->host = *host;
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
