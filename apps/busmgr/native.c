/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the shared bus manager model. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <busmgr/model.h>
#include <busmgr/view.h>

struct busm_state {
	int bus;
	busmgr_model model;
	bool model_ready;
	bool live_updates_failed;
	uint64_t bus_watch;
	const struct aux_app_native_host *host;
};

struct busm_rows {
	ipcbus_value *array;
	char (*folders)[BUSMGR_PATH_MAX];
	size_t folder_count, folder_capacity;
	bool failed;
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
	if (state->model_ready)
		return 0;
	if (busmgr_model_init_deferred(&state->model, state->bus, "/") < 0)
		return -1;
	state->model_ready = true;
	if (state->host && state->host->watch_fd &&
	    state->host->watch_fd(state->host->ctx, state->bus,
		    POLLIN | POLLHUP | POLLERR, "on_bus_fd", state, &state->bus_watch) < 0)
		state->live_updates_failed = true;
	return 0;
}

/* A failed listing is retried at the background pace, as the C version does. */
static int busm_list_bus(struct busm_state *state)
{
	if (!busmgr_refresh(&state->model))
		return 0;
	state->model.refresh_due = false;
	state->model.bg_refresh_due = true;
	return -1;
}

static int map_set_take(ipcbus_value *map, const char *key, ipcbus_value *item)
{
	if (!item)
		return -1;
	/* A positive errno says it failed, and the item is freed then. */
	return ipcbus_value_set(map, key, item) ? -1 : 0;
}

static int map_set_string(ipcbus_value *map, const char *key, const char *value)
{
	return map_set_take(map, key, ipcbus_value_string(value ? value : ""));
}

static int map_set_int(ipcbus_value *map, const char *key, int64_t value)
{
	return map_set_take(map, key, ipcbus_value_int(value));
}

static int map_set_bool(ipcbus_value *map, const char *key, bool value)
{
	return map_set_take(map, key, ipcbus_value_bool(value));
}

/* A message for the script to translate; an empty map says there is none. */
static ipcbus_value *message_value(busmgr_message message)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item)
		return NULL;
	if (map_set_string(item, "format", message.format) < 0 ||
	    map_set_string(item, "text", message.text) < 0 ||
	    map_set_bool(item, "translate", message.translate_text) < 0 ||
	    map_set_int(item, "number", message.number) < 0) {
		ipcbus_value_free(item);
		return NULL;
	}
	return item;
}

static ipcbus_value *error_value(const struct busm_state *state)
{
	busmgr_message message = busmgr_model_error_message(&state->model);

	if (!message.format)
		message.text = "", message.translate_text = false;
	return message_value(message);
}

static const char *kind_name(int64_t kind)
{
	switch (kind) {
	case IPCBUS_OBJ_PROPERTY:
		return "Property";
	case IPCBUS_OBJ_METHOD:
		return "Method";
	case IPCBUS_OBJ_CHANNEL:
		return "Channel";
	default:
		return "Object";
	}
}

static ipcbus_value *row_value(const char *type, const char *path, const char *name,
	int64_t kind, const char *description)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item)
		return NULL;
	if (map_set_string(item, "type", type) < 0 ||
	    map_set_string(item, "path", path) < 0 ||
	    map_set_string(item, "name", name) < 0 ||
	    map_set_int(item, "kind", kind) < 0 ||
	    map_set_string(item, "kindName", kind_name(kind)) < 0 ||
	    map_set_string(item, "description", description) < 0) {
		ipcbus_value_free(item);
		return NULL;
	}
	return item;
}

static void rows_append(struct busm_rows *rows, ipcbus_value *item)
{
	if (!item || ipcbus_value_append(rows->array, item)) {
		rows->failed = true;
	}
}

static void rows_entry(const busmgr_entry *entry, bool header, void *opaque)
{
	ipcbus_value *item;

	if (!header) {
		rows_append(opaque, row_value("entry", entry->path, entry->name,
			entry->kind, entry->description));
		return;
	}
	/* A header also says which member it was made from, as the C trace does. */
	item = row_value("header", entry->path, "", 0, "");
	if (item && (map_set_string(item, "member", entry->name) < 0 ||
		     map_set_int(item, "memberKind", entry->kind) < 0)) {
		ipcbus_value_free(item);
		item = NULL;
	}
	rows_append(opaque, item);
}

static bool rows_folder(const char *name, const char *path, void *opaque)
{
	struct busm_rows *rows = opaque;

	for (size_t i = 0; i < rows->folder_count; i++)
		if (!strcmp(rows->folders[i], path))
			return false;
	if (rows->folder_count == rows->folder_capacity) {
		size_t capacity = rows->folder_capacity ? rows->folder_capacity * 2U : 32U;
		char (*grown)[BUSMGR_PATH_MAX] = realloc(rows->folders, capacity * sizeof(*grown));

		if (!grown) {
			rows->failed = true;
			return false;
		}
		rows->folders = grown;
		rows->folder_capacity = capacity;
	}
	snprintf(rows->folders[rows->folder_count++], BUSMGR_PATH_MAX, "%s", path);
	rows_append(rows, row_value("folder", path, name, 0, ""));
	return true;
}

static int busm_rows(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	struct busm_rows rows = {0};
	const busmgr_tree_sink sink = {
		.entry = rows_entry, .folder = rows_folder, .opaque = &rows,
	};
	const char *filter, *dir;
	ipcbus_value *out;
	size_t shown;

	(void)count;
	filter = ipcbus_value_as_string(args[0].value, NULL);
	dir = ipcbus_value_as_string(args[1].value, NULL);
	if (!filter || !dir || dir[0] != '/')
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	(void)busmgr_set_filter(&state->model, filter);
	if (state->model.refresh_due)
		(void)busm_list_bus(state);
	(void)busmgr_take_tree_dirty(&state->model);
	rows.array = ipcbus_value_array();
	out = ipcbus_value_map();
	if (!rows.array || !out)
		goto oom;
	shown = busmgr_tree_build(&state->model, dir, &sink);
	if (rows.failed || map_set_int(out, "shown", (int64_t)shown) < 0 ||
	    map_set_take(out, "error", error_value(state)) < 0)
		goto oom;
	if (map_set_take(out, "rows", rows.array) < 0) {
		rows.array = NULL;
		goto oom;
	}
	free(rows.folders);
	result->value = out;
	return 0;
oom:
	free(rows.folders);
	ipcbus_value_free(rows.array);
	ipcbus_value_free(out);
	return errno = ENOMEM, -1;
}

static int busm_select(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name;
	int64_t kind;

	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !path[0] || !name || !ipcbus_value_as_int(args[2].value, &kind))
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	/* A failure to read stays in the model, which the details show. */
	if (name[0])
		(void)busmgr_select_object(&state->model, path, name, kind);
	else
		(void)busmgr_select_path(&state->model, path);
	return 0;
}

static int property_append(ipcbus_value *array, const busmgr_property *property)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item || map_set_string(item, "name", property->name) < 0 ||
	    map_set_int(item, "state", property->state) < 0 ||
	    map_set_string(item, "value", property->value) < 0) {
		ipcbus_value_free(item);
		return -1;
	}
	return ipcbus_value_append(array, item) ? -1 : 0;
}

static int busm_details(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const busmgr_model *model;
	ipcbus_value *out, *properties, *methods, *channels;
	int failed;

	(void)args;
	(void)count;
	if (busm_ready(state) < 0)
		return -1;
	model = &state->model;
	out = ipcbus_value_map();
	properties = ipcbus_value_array();
	methods = ipcbus_value_array();
	channels = ipcbus_value_array();
	if (!out || !properties || !methods || !channels)
		goto oom;
	for (size_t i = 0; i < model->property_count; i++)
		if (property_append(properties, &model->properties[i]) < 0)
			goto oom;
	for (size_t i = 0; i < model->count; i++) {
		const busmgr_entry *entry = &model->entries[i];
		ipcbus_value *item;

		if ((entry->kind != IPCBUS_OBJ_METHOD && entry->kind != IPCBUS_OBJ_CHANNEL) ||
		    strcmp(entry->path, model->path))
			continue;
		item = row_value("entry", entry->path, entry->name, entry->kind, entry->description);
		if (!item || ipcbus_value_append(entry->kind == IPCBUS_OBJ_METHOD ?
				methods : channels, item))
			goto oom;
	}
	if (map_set_string(out, "path", model->path) < 0 ||
	    map_set_string(out, "name", model->name) < 0 ||
	    map_set_bool(out, "listening", model->channel_listening) < 0 ||
	    map_set_string(out, "listeningPath", model->channel_path) < 0 ||
	    map_set_string(out, "listeningName", model->channel_name) < 0 ||
	    map_set_take(out, "error", error_value(state)) < 0)
		goto oom;
	/* The map takes all three, also when that fails. */
	failed = map_set_take(out, "properties", properties);
	failed |= map_set_take(out, "methods", methods);
	failed |= map_set_take(out, "channels", channels);
	properties = methods = channels = NULL;
	if (failed)
		goto oom;
	state->model.details_dirty = false;
	result->value = out;
	return 0;
oom:
	ipcbus_value_free(properties);
	ipcbus_value_free(methods);
	ipcbus_value_free(channels);
	ipcbus_value_free(out);
	return errno = ENOMEM, -1;
}

/* A row may outlive its member: the listing still has to hold it at the selected path. */
static int busm_member(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	const char *path, *name;
	int64_t kind;
	bool found = false;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	name = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !name || !ipcbus_value_as_int(args[2].value, &kind))
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	if (!strcmp(path, state->model.path))
		for (size_t i = 0; !found && i < state->model.count; i++) {
			const busmgr_entry *entry = &state->model.entries[i];

			found = entry->kind == kind && !strcmp(entry->path, path) &&
				!strcmp(entry->name, name);
		}
	result->value = ipcbus_value_bool(found);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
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
	if (!strcmp(type, "none")) argument = BUSMGR_ARGUMENT_NONE;
	else if (!strcmp(type, "string")) argument = BUSMGR_ARGUMENT_STRING;
	else if (!strcmp(type, "integer")) argument = BUSMGR_ARGUMENT_INTEGER;
	else if (!strcmp(type, "boolean")) argument = BUSMGR_ARGUMENT_BOOLEAN;
	else if (!strcmp(type, "json")) argument = BUSMGR_ARGUMENT_JSON;
	else return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	rc = busmgr_call(&state->model, path, name, argument, text ? text : "", &request);
	if (rc < 0 && !request)
		return -1;
	out = ipcbus_value_map();
	if (!out || map_set_int(out, "request", (int64_t)request) < 0 ||
	    map_set_bool(out, "accepted", !rc) < 0 ||
	    map_set_take(out, "message", message_value(busmgr_call_message(&state->model))) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	result->value = out;
	return 0;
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
	if (busm_ready(state) < 0)
		return -1;
	/* A failure to subscribe stays in the model, which the details show. */
	(void)busmgr_toggle_channel(&state->model, path, name);
	result->value = ipcbus_value_bool(state->model.channel_listening);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int busm_log(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);

	(void)args;
	(void)count;
	if (busm_ready(state) < 0)
		return -1;
	result->value = ipcbus_value_string(busmgr_log_text(&state->model));
	if (!result->value)
		return errno = ENOMEM, -1;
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

/* force lists again; otherwise only when a change is still pending. */
static int busm_refresh(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	int64_t force;

	(void)count;
	(void)result;
	if (!ipcbus_value_as_int(args[0].value, &force))
		return errno = EINVAL, -1;
	if (busm_ready(state) < 0)
		return -1;
	if (force || busmgr_needs_refresh(&state->model))
		(void)busm_list_bus(state);
	return 0;
}

/*
 * Takes what the bus sent and says what changed since the last time. The
 * timeout is that of the pending call: only a poll ends an overdue one.
 */
static int busm_sync(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct busm_state *state = busm_data(script);
	busmgr_model *model;
	ipcbus_value *out;
	unsigned tree;

	(void)args;
	(void)count;
	if (busm_ready(state) < 0)
		return -1;
	model = &state->model;
	if (ipcbus_poll(state->bus, 0) < 0 && errno != EINTR && errno != EAGAIN) {
		/* A dead descriptor stays readable: stop watching it. */
		if (state->bus_watch && state->host->unwatch_fd)
			(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
		state->bus_watch = 0;
		state->live_updates_failed = true;
	}
	if (model->refresh_due)
		(void)busm_list_bus(state);
	tree = busmgr_take_tree_dirty(model);
	out = ipcbus_value_map();
	if (!out || map_set_bool(out, "tree", tree & BUSMGR_TREE_REFRESH) < 0 ||
	    map_set_bool(out, "details", model->details_dirty) < 0 ||
	    map_set_bool(out, "log", model->log_dirty) < 0 ||
	    map_set_bool(out, "call", model->call_dirty) < 0 ||
	    map_set_bool(out, "live", !state->live_updates_failed) < 0 ||
	    map_set_bool(out, "stale", busmgr_needs_refresh(model)) < 0 ||
	    map_set_bool(out, "callPending", model->call_pending) < 0 ||
	    map_set_int(out, "callRequest", (int64_t)model->call_result_request) < 0 ||
	    map_set_int(out, "callKind", model->call_kind) < 0 ||
	    map_set_int(out, "callStatus", model->call_status) < 0 ||
	    map_set_string(out, "callResult",
		    model->call_dirty ? model->call_result : "") < 0 ||
	    map_set_int(out, "callLength",
		    model->call_result ? (int64_t)strlen(model->call_result) : 0) < 0 ||
	    map_set_int(out, "timeout", model->call_pending ?
		    ipcbus_timeout(state->bus) : -1) < 0 ||
	    map_set_take(out, "message", message_value(busmgr_call_message(model))) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	model->details_dirty = false;
	model->log_dirty = false;
	model->call_dirty = false;
	result->value = out;
	return 0;
}

static const script_api busm_apis[] = {
	{"busm.rows", "ss", 'v', busm_rows},
	{"busm.select", "ssi", '-', busm_select},
	{"busm.details", "", 'v', busm_details},
	{"busm.member", "ssi", 'v', busm_member},
	{"busm.call", "ssss", 'v', busm_call},
	{"busm.channel", "ss", 'v', busm_channel},
	{"busm.log", "", 'v', busm_log},
	{"busm.clear_events", "", '-', busm_clear_events},
	{"busm.refresh", "i", '-', busm_refresh},
	{"busm.sync", "", 'v', busm_sync},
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