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
	bool model_ready;
	bool live_updates_failed;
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
			state->live_updates_failed = true;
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

static const char *model_error_text(const busmgr_model *model)
{
	static char text[BUSMGR_STATUS_MAX];
	const char *reason = model->error_code ? strerror(model->error_code) :
		"unknown error";
	const char *operation;

	switch (model->error) {
	case BUSMGR_ERROR_LIST: operation = "Could not list objects"; break;
	case BUSMGR_ERROR_WATCH: operation = "Could not watch properties"; break;
	case BUSMGR_ERROR_NAME_WATCH: operation = "Could not watch object names"; break;
	case BUSMGR_ERROR_READ: operation = "Could not read properties"; break;
	case BUSMGR_ERROR_SUBSCRIBE: operation = "Could not subscribe"; break;
	default: operation = ""; break;
	}
	if (!operation[0])
		return "";
	snprintf(text, sizeof(text), "%s: %s", operation, reason);
	return text;
}

static const char *call_result_text(const busmgr_model *model)
{
	static char text[BUSMGR_STATUS_MAX];

	switch (model->call_kind) {
	case BUSMGR_CALL_VALUE:
		return model->call_result ? model->call_result : "";
	case BUSMGR_CALL_INTEGER_EXPECTED:
		return "Integer expected";
	case BUSMGR_CALL_BOOLEAN_EXPECTED:
		return "True or false expected";
	case BUSMGR_CALL_JSON_INVALID:
		return "Invalid JSON";
	case BUSMGR_CALL_REMOTE_ERROR:
		if (model->call_result)
			snprintf(text, sizeof(text), "Method failed: %s", model->call_result);
		else
			snprintf(text, sizeof(text), "Method failed");
		return text;
	case BUSMGR_CALL_STATUS:
		snprintf(text, sizeof(text), "Method returned status %d", model->call_status);
		return text;
	case BUSMGR_CALL_FAILED:
		snprintf(text, sizeof(text), "Call failed: %s",
			strerror(model->call_status > 0 ? model->call_status : EIO));
		return text;
	case BUSMGR_CALL_NONE:
		return "No reply value";
	default:
		return "";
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
	if (map_set_string(item, "value", property->value) < 0)
		return -1;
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
	if (busmgr_select_object(&state->model, path, name, kind) < 0 &&
	    state->model.error == BUSMGR_ERROR_NONE)
		return -1;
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
	    map_set_bool(item, "listening", state->model.channel_listening &&
		!strcmp(state->model.channel_path, path) &&
		!strcmp(state->model.channel_name, name)) < 0 ||
	    map_set_string(item, "listeningPath", state->model.channel_path) < 0 ||
	    map_set_string(item, "listeningName", state->model.channel_name) < 0 ||
	    map_set_bool(item, "liveUpdates", !state->live_updates_failed) < 0 ||
	    map_set_string(item, "error", model_error_text(&state->model)) < 0 ||
	    map_set_value_take(item, "properties", &properties) < 0 ||
	    map_set_value_take(item, "methods", &methods) < 0 ||
	    map_set_value_take(item, "channels", &channels) < 0 ||
	    map_set_string(item, "events", busmgr_log_text(&state->model)) < 0)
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

static int busm_call(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name, *type, *text;
	ipcbus_value *out;
	busmgr_argument_type argument;
	uint64_t request = 0;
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
	if (!strcmp(type, "none")) argument = BUSMGR_ARGUMENT_NONE;
	else if (!strcmp(type, "string")) argument = BUSMGR_ARGUMENT_STRING;
	else if (!strcmp(type, "integer")) argument = BUSMGR_ARGUMENT_INTEGER;
	else if (!strcmp(type, "boolean")) argument = BUSMGR_ARGUMENT_BOOLEAN;
	else if (!strcmp(type, "json")) argument = BUSMGR_ARGUMENT_JSON;
	else return errno = EINVAL, -1;
	rc = busmgr_call(&state->model, path, name, argument, text ? text : "", &request);
	out = ipcbus_value_map();
	if (!out || map_set_int(out, "request", (int64_t)request) < 0 ||
	    map_set_bool(out, "pending", state->model.call_pending) < 0 ||
	    map_set_int(out, "kind", state->model.call_kind) < 0 ||
	    map_set_int(out, "status", state->model.call_status) < 0 ||
	    map_set_string(out, "error", call_result_text(&state->model)) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	if (rc < 0)
		map_set_bool(out, "accepted", false);
	else
		map_set_bool(out, "accepted", true);
	result->value = out;
	return 0;
}

static int busm_channel(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name;
	int rc;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !name || !path[0] || !name[0])
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	rc = busmgr_toggle_channel(&state->model, path, name);
	if (rc < 0)
		return -1;
	result->value = ipcbus_value_bool(state->model.channel_listening);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int busm_events(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	ipcbus_value *out;

	(void)args;
	(void)count;
	out = ipcbus_value_map();
	if (!out || map_set_bool(out, "listening", state->model.channel_listening) < 0 ||
	    map_set_string(out, "path", state->model.channel_path) < 0 ||
	    map_set_string(out, "name", state->model.channel_name) < 0 ||
	    map_set_string(out, "log", busmgr_log_text(&state->model)) < 0)
		goto oom;
	result->value = out;
	return 0;
oom:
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
	out = ipcbus_value_map();
	if (!out || map_set_int(out, "events", events < 0 ? 0 : events) < 0 ||
	    map_set_bool(out, "refresh", refresh) < 0 ||
	    map_set_bool(out, "detailsDirty", state->model.details_dirty) < 0 ||
	    map_set_bool(out, "logDirty", state->model.log_dirty) < 0 ||
	    map_set_bool(out, "callDirty", state->model.call_dirty) < 0 ||
	    map_set_bool(out, "liveUpdates", !state->live_updates_failed) < 0 ||
	    map_set_bool(out, "callPending", state->model.call_pending) < 0 ||
	    map_set_int(out, "callKind", state->model.call_kind) < 0 ||
	    map_set_int(out, "callStatus", state->model.call_status) < 0 ||
	    map_set_int(out, "callRequest", (int64_t)state->model.call_result_request) < 0 ||
	    map_set_string(out, "callText", call_result_text(&state->model)) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	state->model.details_dirty = false;
	state->model.log_dirty = false;
	state->model.call_dirty = false;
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
	if (state->model_ready)
		busmgr_clear_log(&state->model);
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
