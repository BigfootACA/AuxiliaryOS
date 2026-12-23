/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native adapter for the shared log model and the event driven Follow channel. */

#include "log-viewer-private.h"
#include <aux-log.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOGV_DEFAULT_PER_PAGE 128U
#define LOGV_MIN_PER_PAGE 64U
#define LOGV_MAX_PER_PAGE 1000000U

struct logv_state {
	struct aux_app_native_host host;
	char path[256];
	uint64_t follow_watch;
	bool follow_watched;
	int follow_bus;
	int follow_subscription;
};

static size_t logv_per_page_load(void)
{
	size_t value = LOGV_DEFAULT_PER_PAGE;

	log_viewer_settings_load(&value);
	if (value < LOGV_MIN_PER_PAGE || value > LOGV_MAX_PER_PAGE)
		value = LOGV_DEFAULT_PER_PAGE;
	return value;
}

static int logv_per_page_save(size_t value)
{
	if (value < LOGV_MIN_PER_PAGE || value > LOGV_MAX_PER_PAGE) {
		errno = EINVAL;
		return -1;
	}
	return log_viewer_settings_save(value);
}

static log_viewer_filter logv_filter_for_level(int64_t level)
{
	if (level <= LOG_VIEWER_LEVEL_ERROR)
		return LOG_VIEWER_FILTER_ERRORS;
	if (level <= LOG_VIEWER_LEVEL_WARNING)
		return LOG_VIEWER_FILTER_WARNINGS;
	return LOG_VIEWER_FILTER_ALL;
}

static int logv_line_match(
	const log_viewer_line *line, int64_t level, const char *filter
)
{
	char text[768];

	if (!line || !log_viewer_line_shown(line, logv_filter_for_level(level)))
		return 0;
	if (!filter || !filter[0])
		return 1;
	snprintf(text, sizeof(text), "%s %s", line->time, line->message);
	return strstr(text, filter) != NULL;
}

static ipcbus_value *logv_line_value(const log_viewer_line *line)
{
	ipcbus_value *map = ipcbus_value_map();

	if (!map || ipcbus_value_set(map, "time",
		ipcbus_value_string(line->time)) < 0 ||
	    ipcbus_value_set(map, "message",
		ipcbus_value_string(line->message)) < 0 ||
	    ipcbus_value_set(map, "level",
		ipcbus_value_int((int64_t)line->level)) < 0 ||
	    ipcbus_value_set(map, "sequence",
		ipcbus_value_int((int64_t)line->sequence)) < 0) {
		ipcbus_value_free(map);
		return NULL;
	}
	return map;
}

static int logv_read_page(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t level = AUX_LOG_VERBOSE, offset = 0, limit = LOGV_DEFAULT_PER_PAGE;
	const char *filter = "";
	log_viewer_model model = {0};
	ipcbus_value *map = NULL, *lines = NULL;
	size_t matching = 0, skipped = 0;

	(void)count;
	if (!st || !ipcbus_value_as_int(args[0].value, &level) ||
	    !(filter = ipcbus_value_as_string(args[1].value, NULL)) ||
	    !ipcbus_value_as_int(args[2].value, &offset) ||
	    !ipcbus_value_as_int(args[3].value, &limit) || offset < 0 || limit < 1) {
		errno = EINVAL;
		return -1;
	}
	if (level < 0)
		level = 0;
	if (level > AUX_LOG_VERBOSE)
		level = AUX_LOG_VERBOSE;
	if (limit > LOGV_MAX_PER_PAGE)
		limit = LOGV_MAX_PER_PAGE;
	if (log_viewer_model_load(&model, st->path) < 0)
		return -1;
	map = ipcbus_value_map();
	lines = ipcbus_value_array();
	if (!map || !lines)
		goto fail;
	for (size_t index = 0; index < model.count; index++) {
		const log_viewer_line *line = &model.lines[index];

		if (!logv_line_match(line, level, filter))
			continue;
		matching++;
		if ((int64_t)matching <= offset)
			continue;
		if ((int64_t)(matching - (size_t)offset) <= limit) {
			ipcbus_value *item = logv_line_value(line);

			if (!item || ipcbus_value_append(lines, item) < 0) {
				ipcbus_value_free(item);
				goto fail;
			}
			skipped++;
		}
	}
	if (ipcbus_value_set(map, "lines", lines) < 0)
		goto fail;
	lines = NULL;
	if (ipcbus_value_set(map, "matching", ipcbus_value_int((int64_t)matching)) < 0 ||
	    ipcbus_value_set(map, "total", ipcbus_value_int((int64_t)model.count)) < 0 ||
	    ipcbus_value_set(map, "offset", ipcbus_value_int(offset)) < 0 ||
	    ipcbus_value_set(map, "has_more",
		ipcbus_value_bool(offset + (int64_t)skipped < (int64_t)matching)) < 0)
		goto fail;
	log_viewer_model_clear(&model);
	result->value = map;
	return 0;
fail:
	log_viewer_model_clear(&model);
	ipcbus_value_free(lines);
	ipcbus_value_free(map);
	errno = ENOMEM;
	return -1;
}

static int logv_read(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t level, limit;
	const char *filter;
	ipcbus_value *offset, *limit_value;
	script_value page_args[4];

	(void)count;
	if (!st || !ipcbus_value_as_int(args[0].value, &level) ||
	    !(filter = ipcbus_value_as_string(args[1].value, NULL)) ||
	    !ipcbus_value_as_int(args[2].value, &limit))
		return -1;
	offset = ipcbus_value_int(0);
	limit_value = ipcbus_value_int(limit);
	if (!offset || !limit_value) {
		ipcbus_value_free(offset);
		ipcbus_value_free(limit_value);
		return -1;
	}
	page_args[0].value = ipcbus_value_int(level);
	page_args[1].value = ipcbus_value_string(filter);
	page_args[2].value = offset;
	page_args[3].value = limit_value;
	{
		int rc = logv_read_page(script, page_args, 4, result);

		ipcbus_value_free(page_args[0].value);
		ipcbus_value_free(page_args[1].value);
		ipcbus_value_free(page_args[2].value);
		ipcbus_value_free(page_args[3].value);
		return rc;
	}
}

static int logv_set_path(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	const char *path;

	(void)count;
	(void)result;
	if (!st || !(path = ipcbus_value_as_string(args[0].value, NULL)) ||
	    !path[0] || strlen(path) >= sizeof(st->path)) {
		errno = EINVAL;
		return -1;
	}
	snprintf(st->path, sizeof(st->path), "%s", path);
	return 0;
}

static int logv_export(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t level;
	const char *filter;
	log_viewer_model model = {0};
	size_t capacity = 4096, used = 0;
	char *text;

	(void)count;
	if (!st || !ipcbus_value_as_int(args[0].value, &level) ||
	    !(filter = ipcbus_value_as_string(args[1].value, NULL)) ||
	    log_viewer_model_load(&model, st->path) < 0)
		return -1;
	text = malloc(capacity);
	if (!text)
		goto fail;
	for (size_t index = 0; index < model.count; index++) {
		const log_viewer_line *line = &model.lines[index];
		int length;

		if (!logv_line_match(line, level, filter))
			continue;
		length = snprintf(NULL, 0, "[%s] %s\n", line->time, line->message);
		if (length < 0)
			goto fail_text;
		if (used + (size_t)length + 1 > capacity) {
			size_t next = capacity;
			char *grown;

			while (next < used + (size_t)length + 1)
				next *= 2U;
			grown = realloc(text, next);
			if (!grown)
				goto fail_text;
			text = grown;
			capacity = next;
		}
		used += (size_t)snprintf(text + used, capacity - used,
			"[%s] %s\n", line->time, line->message);
	}
	text[used] = '\0';
	result->value = ipcbus_value_string(text);
	free(text);
	log_viewer_model_clear(&model);
	return result->value ? 0 : -1;
fail_text:
	free(text);
fail:
	log_viewer_model_clear(&model);
	return -1;
}

static void logv_follow_event(
	int bus, int subscription, const ipcbus_message *message, void *opaque
)
{
	struct logv_state *st = opaque;

	(void)bus;
	(void)subscription;
	if (!st || !message || (message->type != IPCBUS_MSG_EVENT &&
		message->type != IPCBUS_MSG_LOST))
		return;
	if (st->host.emit_event)
		(void)st->host.emit_event(st->host.ctx, "on_log", NULL, "follow", NULL);
}

static int logv_follow_start(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!st)
		return -1;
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
	if (st->follow_subscription < 0)
		goto fail;
	if (!st->host.watch_fd || st->host.watch_fd(st->host.ctx, st->follow_bus,
		POLLIN | POLLERR | POLLHUP, "on_log_fd", st, &st->follow_watch) < 0)
		goto fail;
	st->follow_watched = true;
	return 0;
fail:
	if (st->follow_subscription >= 0)
		(void)ipcbus_close(st->follow_subscription);
	st->follow_subscription = -1;
	if (st->follow_bus >= 0)
		ipcbus_destroy(st->follow_bus);
	st->follow_bus = -1;
	return -1;
}

static int logv_follow_stop(struct logv_state *st)
{
	if (!st || (!st->follow_watched && st->follow_bus < 0))
		return 0;
	if (st->follow_watched && st->host.unwatch_fd)
		(void)st->host.unwatch_fd(st->host.ctx, st->follow_watch);
	st->follow_watched = false;
	if (st->follow_subscription >= 0)
		(void)ipcbus_close(st->follow_subscription);
	st->follow_subscription = -1;
	if (st->follow_bus >= 0)
		ipcbus_destroy(st->follow_bus);
	st->follow_bus = -1;
	return 0;
}

static int logv_follow_poll(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t watch_id;
	int rc;

	(void)count;
	(void)result;
	if (!st || st->follow_bus < 0 ||
	    !ipcbus_value_as_int(args[0].value, &watch_id) ||
	    (uint64_t)watch_id != st->follow_watch) {
		errno = ENOENT;
		return -1;
	}
	rc = ipcbus_poll(st->follow_bus, 0);
	if (rc < 0) {
		int saved = errno;

		(void)logv_follow_stop(st);
		errno = saved;
	}
	return rc;
}

static int logv_follow_stop_api(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	(void)args;
	(void)count;
	(void)result;
	return logv_follow_stop(script_call_data(script));
}

static int logv_settings(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	struct logv_state *st = script_call_data(script);
	int64_t value;

	(void)args;
	(void)count;
	if (!st)
		return -1;
	value = (int64_t)logv_per_page_load();
	result->value = ipcbus_value_int(value);
	return result->value ? 0 : -1;
}

static int logv_set_settings(
	struct script *script, script_value *args, size_t count,
	script_value *result
)
{
	int64_t value;

	(void)script;
	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &value) || value < LOGV_MIN_PER_PAGE ||
	    value > LOGV_MAX_PER_PAGE) {
		errno = EINVAL;
		return -1;
	}
	return logv_per_page_save((size_t)value);
}

static const script_api logv_apis[] = {
	{"logv.read", "isi", 'v', logv_read},
	{"logv.read_page", "isii", 'v', logv_read_page},
	{"logv.set_path", "s", '-', logv_set_path},
	{"logv.export", "is", 's', logv_export},
	{"logv.follow", "", '-', logv_follow_start},
	{"logv.stop_follow", "", '-', logv_follow_stop_api},
	{"logv.poll_follow", "i", '-', logv_follow_poll},
	{"logv.per_page", "", 'i', logv_settings},
	{"logv.set_per_page", "i", '-', logv_set_settings},
};

static void logv_fini(void *opaque)
{
	struct logv_state *st = opaque;

	if (!st)
		return;
	(void)logv_follow_stop(st);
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
	    !host->register_apis || !host->watch_fd || !host->unwatch_fd) {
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
	if (host->register_apis(host->ctx, logv_apis,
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
