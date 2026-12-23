/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the shared bus manager model. */

#include <busctl.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <busmgr/model.h>

struct busm_state {
	int bus;
	busmgr_model model;
	int channel_watch;
	char channel_path[BUSMGR_PATH_MAX];
	char channel_name[BUSMGR_NAME_MAX];
	char event_log[BUSMGR_LOG_COUNT][BUSMGR_LOG_LINE_MAX];
	size_t event_first;
	size_t event_count;
	bool model_ready;
	uint64_t bus_watch;
	const struct aux_app_native_host *host;
};

static struct busm_state *busm_data(struct script *script)
{
	return script_call_data(script);
}

static int busm_ready(struct busm_state *state)
{
	if (!state || state->bus < 0) {
		errno = EINVAL;
		return -1;
	}
	if (!state->model_ready) {
		if (busmgr_model_init_deferred(&state->model, state->bus, "/") < 0)
			return -1;
		state->model_ready = true;
		if (state->host && state->host->watch_fd &&
		    state->host->watch_fd(state->host->ctx, state->bus,
			    POLLIN | POLLHUP | POLLERR, "on_bus_fd", state,
			    &state->bus_watch) < 0)
			return -1;
	}
	if (state->model.refresh_due)
		return busmgr_refresh(&state->model);
	return 0;
}

static int map_set_string(ipcbus_value *map, const char *key, const char *value)
{
	ipcbus_value *item = ipcbus_value_string(value ? value : "");

	if (!item)
		return -1;
	if (ipcbus_value_set(map, key, item) < 0) {
		ipcbus_value_free(item);
		return -1;
	}
	return 0;
}

static int map_set_int(ipcbus_value *map, const char *key, int64_t value)
{
	ipcbus_value *item = ipcbus_value_int(value);

	if (!item)
		return -1;
	if (ipcbus_value_set(map, key, item) < 0) {
		ipcbus_value_free(item);
		return -1;
	}
	return 0;
}

static int map_set_bool(ipcbus_value *map, const char *key, bool value)
{
	ipcbus_value *item = ipcbus_value_bool(value);

	if (!item)
		return -1;
	if (ipcbus_value_set(map, key, item) < 0) {
		ipcbus_value_free(item);
		return -1;
	}
	return 0;
}

static int map_set_value_take(ipcbus_value *map, const char *key,
	ipcbus_value **value)
{
	if (!*value || ipcbus_value_set(map, key, *value) < 0)
		return -1;
	*value = NULL;
	return 0;
}

static const char *kind_name(int64_t kind)
{
	switch (kind) {
	case IPCBUS_OBJ_PROPERTY:
		return "property";
	case IPCBUS_OBJ_METHOD:
		return "method";
	case IPCBUS_OBJ_CHANNEL:
		return "channel";
	default:
		return "object";
	}
}

static ipcbus_value *entry_value(const busmgr_entry *entry)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item)
		return NULL;
	if (map_set_string(item, "path", entry->path) < 0 ||
	    map_set_string(item, "name", entry->name) < 0 ||
	    map_set_int(item, "kind", entry->kind) < 0 ||
	    map_set_string(item, "kindName", kind_name(entry->kind)) < 0 ||
	    map_set_int(item, "pid", entry->pid) < 0 ||
	    map_set_int(item, "uid", entry->uid) < 0 ||
	    map_set_int(item, "gid", entry->gid) < 0 ||
	    map_set_int(item, "mode", entry->mode) < 0 ||
	    map_set_string(item, "description", entry->description) < 0) {
		ipcbus_value_free(item);
		return NULL;
	}
	return item;
}

static int busm_list(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *prefix;
	ipcbus_value *array;
	size_t prefix_len;

	(void)count;
	prefix = ipcbus_value_as_string(args[0].value, NULL);
	if (!prefix || !prefix[0])
		prefix = "/";
	if (busm_ready(state) < 0)
		return -1;
	prefix_len = strlen(prefix);
	if (prefix_len >= BUSMGR_PATH_MAX)
		return errno = ENAMETOOLONG, -1;
	array = ipcbus_value_array();
	if (!array)
		return errno = ENOMEM, -1;
	for (size_t i = 0; i < state->model.count; i++) {
		const busmgr_entry *entry = &state->model.entries[i];
		ipcbus_value *item;

		if (strcmp(prefix, "/") &&
		    (strncmp(entry->path, prefix, prefix_len) ||
		     (entry->path[prefix_len] && entry->path[prefix_len] != '/')))
			continue;
		item = entry_value(entry);
		if (!item || ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return errno = ENOMEM, -1;
		}
	}
	result->value = array;
	return 0;
}

static int property_value(const busmgr_property *property, ipcbus_value *item)
{
	if (map_set_string(item, "name", property->name) < 0 ||
	    map_set_int(item, "state", property->state) < 0)
		return -1;
	if (property->value)
		return map_set_string(item, "value", property->value);
	return 0;
}

static int details_array(const struct busm_state *state, int64_t kind,
	const char *path, ipcbus_value *array)
{
	for (size_t i = 0; i < state->model.count; i++) {
		const busmgr_entry *entry = &state->model.entries[i];
		ipcbus_value *item;

		if (entry->kind != kind || strcmp(entry->path, path))
			continue;
		item = entry_value(entry);
		if (!item || ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			return -1;
		}
	}
	return 0;
}

static int busm_inspect(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name;
	int64_t kind;
	ipcbus_value *item, *properties, *methods, *channels;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !name || !ipcbus_value_as_int(args[2].value, &kind))
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	(void)busmgr_select_object(&state->model, path, name, kind);
	item = ipcbus_value_map();
	properties = ipcbus_value_array();
	methods = ipcbus_value_array();
	channels = ipcbus_value_array();
	if (!item || !properties || !methods || !channels)
		goto oom;
	for (size_t i = 0; i < state->model.property_count; i++) {
		ipcbus_value *property = ipcbus_value_map();

		if (!property || property_value(&state->model.properties[i], property) < 0 ||
		    ipcbus_value_append(properties, property) < 0) {
			ipcbus_value_free(property);
			goto oom;
		}
	}
	if (details_array(state, IPCBUS_OBJ_METHOD, path, methods) < 0 ||
	    details_array(state, IPCBUS_OBJ_CHANNEL, path, channels) < 0 ||
	    map_set_string(item, "path", path) < 0 ||
	    map_set_string(item, "name", name) < 0 ||
	    map_set_int(item, "kind", kind) < 0 ||
	    map_set_string(item, "kindName", kind_name(kind)) < 0 ||
	    map_set_bool(item, "listening", state->channel_watch >= 0 &&
		!strcmp(state->channel_path, path) && !strcmp(state->channel_name, name)) < 0 ||
	    map_set_value_take(item, "properties", &properties) < 0 ||
	    map_set_value_take(item, "methods", &methods) < 0 ||
	    map_set_value_take(item, "channels", &channels) < 0 ||
	    map_set_string(item, "events", state->event_count ?
		state->event_log[(state->event_first + state->event_count - 1U) %
			BUSMGR_LOG_COUNT] : "") < 0)
		goto oom;
	result->value = item;
	return 0;
oom:
	ipcbus_value_free(properties);
	ipcbus_value_free(methods);
	ipcbus_value_free(channels);
	ipcbus_value_free(item);
	errno = ENOMEM;
	return -1;
}

static int write_typed(ipcbus_writer *writer, const char *type, const char *text)
{
	char error[128];
	char *end;
	long long integer;
	double number;

	if (!strcmp(type, "none"))
		return 0;
	if (!strcmp(type, "null"))
		return ipcbus_write_null(writer);
	if (!strcmp(type, "string"))
		return ipcbus_write_string(writer, text ? text : "");
	if (!strcmp(type, "integer")) {
		errno = 0;
		integer = strtoll(text ? text : "", &end, 0);
		if (!text || !text[0] || errno || *end)
			return errno = EINVAL, -1;
		return ipcbus_write_int(writer, integer);
	}
	if (!strcmp(type, "number")) {
		errno = 0;
		number = strtod(text ? text : "", &end);
		if (!text || !text[0] || errno || *end)
			return errno = EINVAL, -1;
		return ipcbus_write_number(writer, number);
	}
	if (!strcmp(type, "boolean")) {
		if (text && (!strcmp(text, "true") || !strcmp(text, "1")))
			return ipcbus_write_bool(writer, true);
		if (text && (!strcmp(text, "false") || !strcmp(text, "0")))
			return ipcbus_write_bool(writer, false);
		return errno = EINVAL, -1;
	}
	if (!strcmp(type, "json"))
		return value_parse(writer, text ? text : "", true, error, sizeof(error));
	errno = EINVAL;
	return -1;
}

static int busm_call(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name, *type, *text;
	ipcbus_writer writer;
	ipcbus_result reply = {.timeout_ms = 3000};
	ipcbus_value *out = NULL, *value = NULL;
	int rc;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	type = ipcbus_value_as_string(args[2].value, NULL);
	text = ipcbus_value_as_string(args[3].value, NULL);
	if (!path || !name || !type)
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	ipcbus_writer_init(&writer, NULL, 0);
	rc = write_typed(&writer, type, text);
	if (!rc)
		rc = ipcbus_call_method_writer(state->bus, path, name, &writer, &reply);
	value_fds_close(&writer);
	ipcbus_writer_fini(&writer);
	if (rc < 0) {
		ipcbus_result_release(state->bus, &reply);
		return -1;
	}
	if (reply.status < 0 || (reply.flags & IPCBUS_MSGF_ERROR)) {
		errno = reply.status < 0 ? -reply.status : EIO;
		ipcbus_result_release(state->bus, &reply);
		return -1;
	}
	out = ipcbus_value_map();
	if (!out || map_set_int(out, "status", reply.status) < 0)
		goto oom;
	if (ipcbus_view_type(reply.value) != IPCBUS_TYPE_INVALID &&
	    !ipcbus_view_is_null(reply.value)) {
		value = script_tree_import(reply.value);
		if (!value || ipcbus_value_set(out, "value", value) < 0)
			goto oom;
		value = NULL;
	}
	ipcbus_result_release(state->bus, &reply);
	result->value = out;
	return 0;
oom:
	ipcbus_value_free(value);
	ipcbus_value_free(out);
	ipcbus_result_release(state->bus, &reply);
	errno = ENOMEM;
	return -1;
}

static void busm_event_log(struct busm_state *state, const ipcbus_message *message)
{
	char line[BUSMGR_LOG_LINE_MAX];
	char *value = NULL;
	size_t index;

	snprintf(line, sizeof(line), "%s %s%s%s", message->type == IPCBUS_MSG_LOST ?
		"lost" : "event", message->path ? message->path : "",
		message->path && message->name ? "/" : "", message->name ? message->name : "");
	if (message->type == IPCBUS_MSG_LOST)
		snprintf(line + strlen(line), sizeof(line) - strlen(line), ": %llu events",
			(unsigned long long)message->lost);
	else if (ipcbus_view_type(message->value) != IPCBUS_TYPE_INVALID) {
		value = value_string(message->value, -1);
		if (value)
			snprintf(line + strlen(line), sizeof(line) - strlen(line), " %s", value);
	}
	free(value);
	if (state->event_count < BUSMGR_LOG_COUNT) {
		index = (state->event_first + state->event_count) % BUSMGR_LOG_COUNT;
		state->event_count++;
	} else {
		index = state->event_first;
		state->event_first = (state->event_first + 1U) % BUSMGR_LOG_COUNT;
	}
	snprintf(state->event_log[index], sizeof(state->event_log[index]), "%s", line);
	if (state->host && state->host->emit_event)
		(void)state->host->emit_event(state->host->ctx, "on_bus_event", NULL,
			"channel", line);
}

static void busm_channel_event(int bus, int watch, const ipcbus_message *message,
	void *opaque)
{
	struct busm_state *state = opaque;

	(void)bus;
	(void)watch;
	if (state && message)
		busm_event_log(state, message);
}

static int busm_channel(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !name || !path[0] || !name[0])
		return errno = EINVAL, -1;
	if (state->channel_watch >= 0 && !strcmp(state->channel_path, path) &&
	    !strcmp(state->channel_name, name)) {
		ipcbus_close(state->channel_watch);
		state->channel_watch = -1;
		state->channel_path[0] = state->channel_name[0] = '\0';
	} else {
		int watch = ipcbus_subscribe(state->bus, path, name, busm_channel_event,
			state);

		if (watch < 0)
			return -1;
		if (state->channel_watch >= 0)
			ipcbus_close(state->channel_watch);
		state->channel_watch = watch;
		snprintf(state->channel_path, sizeof(state->channel_path), "%s", path);
		snprintf(state->channel_name, sizeof(state->channel_name), "%s", name);
	}
	result->value = ipcbus_value_bool(state->channel_watch >= 0);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int busm_events(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	ipcbus_value *out, *log;

	(void)args;
	(void)count;
	out = ipcbus_value_map();
	log = ipcbus_value_array();
	if (!out || !log)
		goto oom;
	for (size_t i = 0; i < state->event_count; i++) {
		size_t at = (state->event_first + i) % BUSMGR_LOG_COUNT;
		ipcbus_value *line = ipcbus_value_string(state->event_log[at]);

		if (!line || ipcbus_value_append(log, line) < 0) {
			ipcbus_value_free(line);
			goto oom;
		}
	}
	if (map_set_bool(out, "listening", state->channel_watch >= 0) < 0 ||
	    map_set_string(out, "path", state->channel_path) < 0 ||
	    map_set_string(out, "name", state->channel_name) < 0 ||
	    ipcbus_value_set(out, "log", log) < 0)
		goto oom;
	result->value = out;
	return 0;
oom:
	ipcbus_value_free(log);
	ipcbus_value_free(out);
	errno = ENOMEM;
	return -1;
}

static int busm_refresh(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (busm_ready(state) < 0)
		return -1;
	return busmgr_refresh(&state->model);
}

static int busm_poll(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	ipcbus_value *out;
	int events;
	bool refresh;

	(void)args;
	(void)count;
	if (busm_ready(state) < 0)
		return -1;
	events = ipcbus_poll(state->bus, 0);
	if (events < 0 && errno != EINTR)
		return -1;
	refresh = busmgr_needs_refresh(&state->model);
	if (refresh && busmgr_refresh(&state->model) < 0)
		return -1;
	out = ipcbus_value_map();
	if (!out || map_set_int(out, "events", events < 0 ? 0 : events) < 0 ||
	    map_set_bool(out, "refresh", refresh) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	result->value = out;
	return 0;
}

static int busm_clear_events(struct script *script, script_value *args,
	size_t count, script_value *result)
{
	struct busm_state *state = busm_data(script);

	(void)args;
	(void)count;
	(void)result;
	state->event_first = 0;
	state->event_count = 0;
	return 0;
}

static const script_api busm_apis[] = {
	{"busm.list", "s", 'v', busm_list},
	{"busm.inspect", "ssi", 'v', busm_inspect},
	{"busm.call", "ssss", 'v', busm_call},
	{"busm.channel", "ss", 'v', busm_channel},
	{"busm.events", "", 'v', busm_events},
	{"busm.refresh", "", '-', busm_refresh},
	{"busm.poll", "", 'v', busm_poll},
	{"busm.clear_events", "", '-', busm_clear_events},
};

static void busm_fini(void *opaque)
{
	struct busm_state *state = opaque;

	if (!state)
		return;
	if (state->bus_watch && state->host && state->host->unwatch_fd)
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
	if (state->channel_watch >= 0)
		ipcbus_close(state->channel_watch);
	if (state->model_ready)
		busmgr_model_destroy(&state->model);
	if (state->bus >= 0)
		ipcbus_destroy(state->bus);
	free(state);
}

int aux_app_native_init(const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out, void **opaque_out)
{
	struct busm_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	state = calloc(1, sizeof(*state));
	if (!state)
		return errno = ENOMEM, -1;
	state->bus = ipcbus_create();
	state->channel_watch = -1;
	state->host = host;
	if (state->bus < 0) {
		int error = errno;

		if (state->bus >= 0)
			ipcbus_destroy(state->bus);
		free(state);
		errno = error;
		return -1;
	}
	if (host->register_apis(host->ctx, busm_apis,
			sizeof(busm_apis) / sizeof(*busm_apis), state) < 0) {
		busm_fini(state);
		return -1;
	}
	if (fini_out)
		*fini_out = busm_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
