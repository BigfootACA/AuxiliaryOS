/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* XML adapter: the C log viewer's rows as a widget, and the event driven Follow channel. */

#include "log-viewer-private.h"
#include <aux-log.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/lvgl-window.h>
#include <ipcbus.h>
#include <limits.h>
#include <poll.h>
#include <script/script.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOGV_ARGS_MAX 16U
/* Follow reads what the log gained at most this often. */
#define LOGV_FOLLOW_RELOAD_MS 500U

enum logv_reading {
	LOGV_READ_NONE,
	/* What the log gained, or all of it. */
	LOGV_READ_GAIN,
	LOGV_READ_ALL,
};

/* One read on a thread of its own: a slow log must not hold up the window. */
struct logv_read {
	char path[256];
	/* Where the shown log was read up to, for LOGV_READ_GAIN. */
	log_viewer_model at;
	log_viewer_model added;
	enum logv_reading kind;
	bool whole;
	int error;
	atomic_bool finished;
};

struct logv_state {
	struct aux_app_native_host host;
	log_viewer_ui ui;
	char path[256];
	char query[128];
	/* The read under way, and what was asked for meanwhile. */
	struct logv_read *read;
	enum logv_reading wanted;
	lv_timer_t *reload_timer;
	uint64_t follow_watch;
	uint64_t window_watch;
	bool follow_watched;
	/* Follow is on; the channel is closed while the window is hidden. */
	bool following;
	bool window_watched;
	int follow_bus;
	int follow_subscription;
};

/* The path, the words and the page size, as main() and the dialog set them. */
static void logv_defaults(struct logv_state *st)
{
	log_viewer_ui_init(&st->ui, st->path);
	st->ui.query = st->query;
}

static int logv_read_work(void *opaque, char **result, size_t *length)
{
	struct logv_read *read = opaque;
	int r;

	(void)result;
	(void)length;
	errno = 0;
	if (read->kind == LOGV_READ_GAIN)
		r = log_viewer_model_gain(&read->at, &read->added, &read->whole);
	else
		r = log_viewer_model_load(&read->added, read->path);
	if (r < 0)
		read->error = errno ? errno : EIO;
	atomic_store(&read->finished, true);
	return 0;
}

static void logv_read_free(struct logv_read *read)
{
	if (!read)
		return;
	log_viewer_model_clear(&read->added);
	free(read);
}

/* Shows what a finished read brought; one of a path left since is dropped. */
static void logv_read_take(struct logv_state *st)
{
	struct logv_read *read = st->read;

	if (!read || !atomic_load(&read->finished))
		return;
	st->read = NULL;
	if (st->ui.table && !strcmp(read->path, st->path)) {
		/* A failure is said on the count line. */
		if (read->error) {
			errno = read->error;
			(void)log_viewer_ui_read_failed(&st->ui);
		} else {
			(void)log_viewer_ui_merge(
				&st->ui, &read->added, read->whole, st->following);
		}
	}
	logv_read_free(read);
}

/*
 * Reads the log and shows it when it is there: Follow goes to the newest page,
 * the others keep theirs. What is asked for during a read comes after it.
 */
static void logv_read(struct logv_state *st, enum logv_reading kind)
{
	struct logv_read *read;
	uint64_t id;

	logv_read_take(st);
	if (kind > st->wanted)
		st->wanted = kind;
	if (!st->ui.table || st->read || !st->wanted)
		return;
	if (!(read = calloc(1, sizeof(*read)))) {
		(void)log_viewer_ui_read_failed(&st->ui);
		return;
	}
	read->kind = st->wanted;
	read->whole = read->kind == LOGV_READ_ALL;
	snprintf(read->path, sizeof(read->path), "%s", st->path);
	read->at.cursor = st->ui.model.cursor;
	read->at.cursor_epoch = st->ui.model.cursor_epoch;
	read->at.cleared = st->ui.model.cleared;
	st->wanted = LOGV_READ_NONE;
	if (st->host.submit_work(st->host.ctx, logv_read_work, read, "on_log_read", &id) < 0) {
		(void)log_viewer_ui_read_failed(&st->ui);
		logv_read_free(read);
		return;
	}
	st->read = read;
}

/* A read has ended: whether nothing more is on its way. */
static int logv_read_done(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);

	(void)args;
	(void)count;
	logv_read(st, LOGV_READ_NONE);
	result->value = ipcbus_value_bool(!st->read);
	return result->value ? 0 : -1;
}

static void logv_reload_tick(lv_timer_t *timer)
{
	struct logv_state *st = lv_timer_get_user_data(timer);

	lv_timer_pause(timer);
	if (st->following)
		logv_read(st, LOGV_READ_GAIN);
}

/* One reload for however many records came since the timer was set. */
static void logv_follow_event(
	int bus, int subscription, const ipcbus_message *message, void *opaque
)
{
	struct logv_state *st = opaque;

	(void)bus;
	(void)subscription;
	if (!message || (message->type != IPCBUS_MSG_EVENT &&
		message->type != IPCBUS_MSG_LOST) || !st->reload_timer)
		return;
	if (lv_timer_get_paused(st->reload_timer)) {
		lv_timer_reset(st->reload_timer);
		lv_timer_resume(st->reload_timer);
	}
}

static void logv_follow_close(struct logv_state *st)
{
	if (st->follow_watched)
		(void)st->host.unwatch_fd(st->host.ctx, st->follow_watch);
	st->follow_watched = false;
	if (st->follow_subscription >= 0)
		(void)ipcbus_close(st->follow_subscription);
	st->follow_subscription = -1;
	if (st->follow_bus >= 0)
		ipcbus_destroy(st->follow_bus);
	st->follow_bus = -1;
}

static int logv_follow_open(struct logv_state *st)
{
	int saved;

	if (st->follow_watched)
		return 0;
	if (strcmp(st->path, AUX_LOG_PATH)) {
		errno = ENOTSUP;
		return -1;
	}
	st->follow_bus = ipcbus_create();
	if (st->follow_bus < 0)
		return -1;
	st->follow_subscription = ipcbus_subscribe(st->follow_bus,
		AUX_LOG_PATH, "Follow", logv_follow_event, st);
	if (st->follow_subscription < 0 ||
	    st->host.watch_fd(st->host.ctx, st->follow_bus,
		POLLIN | POLLERR | POLLHUP, "on_log_fd", st, &st->follow_watch) < 0) {
		saved = errno;
		logv_follow_close(st);
		errno = saved;
		return -1;
	}
	st->follow_watched = true;
	return 0;
}

/* Turns Follow on or off: the new state. */
static int logv_follow(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);

	(void)args;
	(void)count;
	if (st->following) {
		st->following = false;
		logv_follow_close(st);
	} else {
		if (logv_follow_open(st) < 0)
			return -1;
		st->following = true;
		logv_read(st, LOGV_READ_ALL);
	}
	result->value = ipcbus_value_bool(st->following);
	return result->value ? 0 : -1;
}

static int logv_follow_poll(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t watch_id;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &watch_id)) {
		errno = EINVAL;
		return -1;
	}
	/* An event already queued for a watch dropped since is not an error. */
	if (!st->follow_watched || (uint64_t)watch_id != st->follow_watch)
		return 0;
	if (ipcbus_poll(st->follow_bus, 0) < 0) {
		int saved = errno;

		st->following = false;
		logv_follow_close(st);
		errno = saved;
		return -1;
	}
	return 0;
}

/* The output the view's window is on. */
static unsigned logv_output(struct logv_state *st)
{
	lv_obj_t *status = st->host.find_widget(st->host.ctx, "summary_lbl");
	aux_lv_window *window = status ?
		aux_lv_window_for_display(lv_obj_get_display(status)) : NULL;

	return window ? aux_lv_window_client(window)->caps.output_index : 0U;
}

/* Parses the launch arguments as main() does, then reads: {help, bad, other_display, once}. */
static int logv_open(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static char name[] = "log-viewer";
	struct logv_state *st = script_call_data(script);
	const ipcbus_value *list = args[0].value;
	size_t argc = ipcbus_value_count(list);
	char *strings[LOGV_ARGS_MAX] = {0};
	char *argv[LOGV_ARGS_MAX + 2U] = {name};
	const char *path = NULL;
	/* No -d: an index the option cannot name. */
	unsigned output = UINT_MAX;
	bool once = false;
	ipcbus_value *map = NULL;
	int parsed, rc = -1;

	(void)count;
	if (ipcbus_value_type(list) != IPCBUS_TYPE_ARRAY || argc > LOGV_ARGS_MAX) {
		errno = EINVAL;
		return -1;
	}
	for (size_t index = 0; index < argc; index++) {
		const char *text = ipcbus_value_as_string(ipcbus_value_at(list, index), NULL);

		if (!text) {
			errno = EINVAL;
			goto out;
		}
		if (!(strings[index] = strdup(text)))
			goto out;
		argv[index + 1U] = strings[index];
	}
	parsed = log_viewer_parse_options((int)argc + 1, argv, &output, &once, &path);
	if (!parsed && path) {
		if (strlen(path) >= sizeof(st->path)) {
			errno = ENAMETOOLONG;
			goto out;
		}
		st->following = false;
		logv_follow_close(st);
		snprintf(st->path, sizeof(st->path), "%s", path);
		st->ui.page = 1;
	}
	map = ipcbus_value_map();
	if (!map ||
	    ipcbus_value_set(map, "help", ipcbus_value_bool(parsed == 1)) ||
	    ipcbus_value_set(map, "bad", ipcbus_value_bool(parsed < 0)) ||
	    ipcbus_value_set(map, "other_display", ipcbus_value_bool(
		!parsed && output != UINT_MAX && output != logv_output(st))) ||
	    ipcbus_value_set(map, "once", ipcbus_value_bool(!parsed && once)) ||
	    ipcbus_value_set(map, "following", ipcbus_value_bool(st->following)) ||
	    ipcbus_value_set(map, "query", ipcbus_value_string(st->query))) {
		ipcbus_value_free(map);
		goto out;
	}
	logv_read(st, LOGV_READ_ALL);
	result->value = map;
	rc = 0;
out:
	for (size_t index = 0; index < argc; index++)
		free(strings[index]);
	return rc;
}

static int logv_attach(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	static const char *const names[LOG_VIEWER_FILTER_COUNT] = {
		"chip_all", "chip_warnings", "chip_errors",
	};
	struct logv_state *st = script_call_data(script);
	lv_obj_t *chips[LOG_VIEWER_FILTER_COUNT], *slider, *status, *label;

	(void)args;
	(void)count;
	(void)result;
	for (unsigned index = 0; index < LOG_VIEWER_FILTER_COUNT; index++)
		chips[index] = st->host.find_widget(st->host.ctx, names[index]);
	status = st->host.find_widget(st->host.ctx, "summary_lbl");
	slider = st->host.find_widget(st->host.ctx, "page_slider");
	label = st->host.find_widget(st->host.ctx, "page_label");
	if (slider && !lv_obj_check_type(slider, &lv_slider_class))
		slider = NULL;
	log_viewer_ui_embed_chrome(&st->ui, chips, status, slider, label);
	return 0;
}

static int logv_refresh(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	(void)result;
	logv_read(script_call_data(script), LOGV_READ_ALL);
	return 0;
}

static int logv_query(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	const char *query = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	if (!query) {
		errno = EINVAL;
		return -1;
	}
	/* A rebuilt view puts the words back into its field; the page stays. */
	if (!strcmp(st->query, query))
		return 0;
	(void)strlcpy(st->query, query, sizeof(st->query));
	/* The lines at hand answer at once. */
	(void)log_viewer_ui_set_page(&st->ui, 1);
	logv_read(st, LOGV_READ_ALL);
	return 0;
}

static int logv_page(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	const char *action = ipcbus_value_as_string(args[0].value, NULL);

	(void)count;
	(void)result;
	if (!action) {
		errno = EINVAL;
		return -1;
	}
	log_viewer_ui_page_action(&st->ui, action);
	return 0;
}

static int logv_newest(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	(void)log_viewer_ui_set_page(&st->ui, SIZE_MAX);
	log_viewer_ui_end(&st->ui);
	return 0;
}

static int logv_zoom(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t delta;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &delta) || delta < -64 || delta > 64) {
		errno = EINVAL;
		return -1;
	}
	log_viewer_ui_zoom(&st->ui, (int)delta);
	return 0;
}

static int logv_per_page(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);

	(void)args;
	(void)count;
	result->value = ipcbus_value_int((int64_t)st->ui.per_page);
	return result->value ? 0 : -1;
}

static int logv_set_per_page(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t value;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &value) ||
	    value < LOG_VIEWER_PER_PAGE_MIN || value > LOG_VIEWER_PER_PAGE_MAX) {
		errno = EINVAL;
		return -1;
	}
	(void)log_viewer_ui_set_per_page(&st->ui, (size_t)value);
	return log_viewer_settings_save((size_t)value);
}

static int logv_hidden(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	bool hidden;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_bool(args[0].value, &hidden)) {
		errno = EINVAL;
		return -1;
	}
	if (hidden) {
		logv_follow_close(st);
		return 0;
	}
	/* Without Follow the rows and the reading position stay as they were. */
	if (!st->following)
		return 0;
	if (logv_follow_open(st) < 0) {
		st->following = false;
		return -1;
	}
	logv_read(st, LOGV_READ_ALL);
	return 0;
}

static const script_api logv_apis[] = {
	{"logv.open", "a", 'v', logv_open},
	{"logv.attach", "", '-', logv_attach},
	{"logv.refresh", "", '-', logv_refresh},
	{"logv.read_done", "", 'b', logv_read_done},
	{"logv.query", "s", '-', logv_query},
	{"logv.page", "s", '-', logv_page},
	{"logv.newest", "", '-', logv_newest},
	{"logv.zoom", "i", '-', logv_zoom},
	{"logv.follow", "", 'b', logv_follow},
	{"logv.poll_follow", "i", '-', logv_follow_poll},
	{"logv.per_page", "", 'i', logv_per_page},
	{"logv.set_per_page", "i", '-', logv_set_per_page},
	{"logv.hidden", "b", '-', logv_hidden},
};

/* The C viewer's pinch; the widgets still get the touches. */
static bool logv_window(const struct window_event *event, void *opaque)
{
	struct logv_state *st = opaque;

	if (st->ui.table && (event->type == WINDOW_EVENT_TOUCH_DOWN ||
		event->type == WINDOW_EVENT_TOUCH_MOTION ||
		event->type == WINDOW_EVENT_TOUCH_UP ||
		event->type == WINDOW_EVENT_TOUCH_CANCEL))
		(void)log_viewer_ui_event(event, &st->ui);
	return false;
}

static lv_obj_t *logv_create_widget(
	lv_obj_t *parent, const char *tag, void *opaque
)
{
	struct logv_state *st = opaque;
	lv_obj_t *table = log_viewer_ui_embed(&st->ui, parent);

	(void)tag;
	if (!table)
		return NULL;
	if (!st->window_watched && st->host.watch_window(st->host.ctx, logv_window, st,
		&st->window_watch) == 0)
		st->window_watched = true;
	if (!st->reload_timer) {
		st->reload_timer = lv_timer_create(logv_reload_tick, LOGV_FOLLOW_RELOAD_MS, st);
		if (st->reload_timer)
			lv_timer_pause(st->reload_timer);
	}
	return table;
}

/* Nothing ends a read of the kernel; the host gives up on one that takes too long. */
static void logv_stop(void *opaque)
{
	(void)opaque;
}

static void logv_fini(void *opaque)
{
	struct logv_state *st = opaque;

	logv_follow_close(st);
	logv_read_free(st->read);
	if (st->window_watched)
		(void)st->host.unwatch_window(st->host.ctx, st->window_watch);
	if (st->reload_timer)
		lv_timer_delete(st->reload_timer);
	log_viewer_ui_destroy(&st->ui);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct logv_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis || !host->register_widget || !host->watch_fd ||
	    !host->unwatch_fd || !host->find_widget || !host->watch_window ||
	    !host->unwatch_window || !host->submit_work || !host->set_stop) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st)
		return -1;
	st->host = *host;
	snprintf(st->path, sizeof(st->path), "%s", AUX_LOG_PATH);
	st->follow_bus = -1;
	st->follow_subscription = -1;
	logv_defaults(st);
	if (host->set_stop(host->ctx, logv_stop, st) < 0 ||
	    host->register_widget(host->ctx, "aux_log_list", logv_create_widget, st) < 0 ||
	    host->register_apis(host->ctx, logv_apis,
		sizeof(logv_apis) / sizeof(*logv_apis), st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = logv_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
