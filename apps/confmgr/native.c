/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the shared configuration manager model. */

#include <conf.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/file-chooser.h>
#include <ipcbus.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <confmgr/model.h>

struct cfg_state {
	int bus;
	confmgr_model model;
	bool loaded;
	bool dirty;
	bool live_updates_failed;
	int subscription;
	uint64_t bus_watch;
	const struct aux_app_native_host *host;
	gui_file_chooser_call *chooser;
	char chooser_path[CONF_PATH_MAX];
};

static struct cfg_state *cfg_data(struct script *script)
{
	return script_call_data(script);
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

static int cfg_switch_namespace(struct cfg_state *state, const char *name)
{
	if (!name || strcmp(name, CONF_NAMESPACE_SYSTEM))
		return errno = EINVAL, -1;
	if (!state->loaded) {
		if (confmgr_model_load(&state->model, state->bus) < 0)
			return -1;
		state->loaded = true;
	}
	return 0;
}

static void cfg_changed(int bus, int watch, const ipcbus_message *message,
	void *opaque)
{
	struct cfg_state *state = opaque;

	(void)bus;
	(void)watch;
	if (state && message && conf_changed(message, "/"))
		state->dirty = true;
}

static int cfg_ready(struct cfg_state *state)
{
	if (!state || state->bus < 0)
		return errno = ENOTCONN, -1;
	if (cfg_switch_namespace(state, CONF_NAMESPACE_SYSTEM) < 0)
		return -1;
	if (state->subscription < 0) {
		state->subscription = conf_watch(state->bus, CONF_NAMESPACE_SYSTEM,
			cfg_changed, state);
		if (state->subscription < 0)
			state->live_updates_failed = true;
		else if (state->host && state->host->watch_fd &&
			state->host->watch_fd(state->host->ctx, state->bus,
				POLLIN | POLLHUP | POLLERR, "on_cfg_fd", state,
				&state->bus_watch) < 0)
			state->live_updates_failed = true;
	}
	return 0;
}

static int cfg_node_map(const confmgr_node *node, ipcbus_value **out)
{
	ipcbus_value *item;
	char text[192];

	if (!node || !out)
		return errno = EINVAL, -1;
	item = ipcbus_value_map();
	if (!item)
		return errno = ENOMEM, -1;
	if (confmgr_node_text(node, text, sizeof(text)) < 0)
		text[0] = '\0';
	if (map_set_string(item, "name", node->name) < 0 ||
	    map_set_string(item, "path", node->path) < 0 ||
	    map_set_int(item, "kind", node->kind) < 0 ||
	    map_set_string(item, "kindName", confmgr_kind_name(node->kind)) < 0 ||
	    map_set_bool(item, "branch", node->kind == CONFMGR_DIRECTORY) < 0 ||
	    map_set_bool(item, "editable", confmgr_node_editable(node)) < 0 ||
	    map_set_bool(item, "secret", node->secret) < 0 ||
	    map_set_bool(item, "unavailable", node->unavailable) < 0 ||
	    map_set_int(item, "children", node->count) < 0 ||
	    map_set_string(item, "preview", text) < 0 ||
	    map_set_string(item, "valueText", text) < 0) {
		ipcbus_value_free(item);
		return errno = ENOMEM, -1;
	}
	*out = item;
	return 0;
}

static int cfg_list(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path;
	confmgr_node *node;
	ipcbus_value *array;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !path)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0 || cfg_switch_namespace(state, ns) < 0)
		return -1;
	node = confmgr_model_node(&state->model, path);
	if (!node || node->kind != CONFMGR_DIRECTORY)
		return errno = ENOTDIR, -1;
	array = ipcbus_value_array();
	if (!array)
		return errno = ENOMEM, -1;
	for (size_t i = 0; i < node->count; i++) {
		ipcbus_value *item = NULL;

		if (cfg_node_map(node->children[i], &item) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return errno = ENOMEM, -1;
		}
	}
	result->value = array;
	return 0;
}

static int cfg_get(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path;
	confmgr_node *node;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !path)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0 || cfg_switch_namespace(state, ns) < 0)
		return -1;
	node = confmgr_model_node(&state->model, path);
	if (!node)
		return errno = ENOENT, -1;
	if (node->secret)
		return errno = EACCES, -1;
	if (!node->value)
		return errno = ENODATA, -1;
	result->value = ipcbus_value_map();
	if (!result->value || map_set_string(result->value, "kind",
		confmgr_kind_name(node->kind)) < 0 ||
	    map_set_string(result->value, "text", node->kind == CONFMGR_STRING ?
		ipcbus_value_as_string(node->value, NULL) : node->path) < 0) {
		ipcbus_value_free(result->value);
		result->value = NULL;
		return errno = ENOMEM, -1;
	}
	if (node->kind != CONFMGR_STRING) {
		char text[8192];
		if (confmgr_node_text(node, text, sizeof(text)) < 0 ||
		    map_set_string(result->value, "text", text) < 0) {
			ipcbus_value_free(result->value);
			result->value = NULL;
			return errno = ENOMEM, -1;
		}
	}
	return 0;
}

static int cfg_rows(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *search;
	ipcbus_value *array;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	search = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !search)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0 || cfg_switch_namespace(state, ns) < 0 ||
	    confmgr_model_search(&state->model, search) < 0)
		return -1;
	array = ipcbus_value_array();
	if (!array)
		return errno = ENOMEM, -1;
	for (size_t i = 0; i < state->model.row_count; i++) {
		ipcbus_value *item = NULL;

		if (cfg_node_map(state->model.rows[i], &item) < 0 ||
		    ipcbus_value_append(array, item) < 0) {
			ipcbus_value_free(item);
			ipcbus_value_free(array);
			return errno = ENOMEM, -1;
		}
	}
	result->value = array;
	return 0;
}

static int cfg_export(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path, *format;
	char *text = NULL;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	format = ipcbus_value_as_string(args[2].value, NULL);
	if (!ns || !path || !format)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0 || cfg_switch_namespace(state, ns) < 0)
		return -1;
	if (confmgr_model_export(&state->model, state->bus, path, format, &text) < 0)
		return -1;
	result->value = ipcbus_value_string(text);
	free(text);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int cfg_save(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path, *file;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	file = ipcbus_value_as_string(args[2].value, NULL);
	if (!ns || !path || !file)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0 || cfg_switch_namespace(state, ns) < 0)
		return -1;
	return confmgr_model_save_file(&state->model, state->bus, path, file);
}

static int cfg_refresh(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);

	(void)args;
	(void)count;
	(void)result;
	state->loaded = false;
	state->dirty = false;
	return cfg_ready(state);
}

static int cfg_poll(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	ipcbus_value *out;
	int events;

	(void)args;
	(void)count;
	if (cfg_ready(state) < 0)
		return -1;
	events = ipcbus_poll(state->bus, 0);
	if (events < 0 && errno != EINTR && errno != EAGAIN)
		return -1;
	out = ipcbus_value_map();
	if (!out || map_set_bool(out, "changed", state->dirty) < 0 ||
	    map_set_bool(out, "liveUpdates", !state->live_updates_failed) < 0 ||
	    map_set_int(out, "events", events < 0 ? 0 : events) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	state->dirty = false;
	result->value = out;
	return 0;
}

static int cfg_status(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	ipcbus_value *out;

	(void)args;
	(void)count;
	out = ipcbus_value_map();
	if (!out || map_set_bool(out, "loaded", state->loaded) < 0 ||
	    map_set_bool(out, "liveUpdates", !state->live_updates_failed) < 0 ||
	    map_set_int(out, "secretError", state->model.secret_error) < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	result->value = out;
	return 0;
}

static void cfg_choose_done(void *opaque, int error,
	const gui_file_chooser_result *result)
{
	struct cfg_state *state = opaque;
	int saved = error;
	char message[128];

	state->chooser = NULL;
	if (!saved && (!result || result->count != 1U))
		saved = EINVAL;
	if (!saved) {
		const gui_file_chooser_file *file = &result->files[0];

		if (file->dirfd < 0 || !file->name[0])
			saved = EINVAL;
		else if (confmgr_model_save_at(&state->model, state->bus,
				state->chooser_path, file->dirfd, file->name) < 0)
			saved = errno ?: EIO;
		if (file->dirfd >= 0)
			close(file->dirfd);
		if (file->fd >= 0)
			close(file->fd);
	}
	state->chooser_path[0] = 0;
	if (!state->host || !state->host->emit_event)
		return;
	if (saved) {
		snprintf(message, sizeof(message), "%d", saved);
		(void)state->host->emit_event(state->host->ctx, "on_cfg_choose",
			NULL, "chooser", message);
	} else {
		(void)state->host->emit_event(state->host->ctx, "on_cfg_choose",
			NULL, "chooser", "ok");
	}
}

static int cfg_choose(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *path;
	struct gui_file_chooser_options options = {
		.mode = GUI_FILE_CHOOSER_SAVE,
		.title = "Save configuration",
		.package = "org.auxiliaryos.confmgr",
	};

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !confmgr_file_path_valid(path))
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0)
		return -1;
	if (state->chooser)
		return errno = EBUSY, -1;
	snprintf(state->chooser_path, sizeof(state->chooser_path), "%s", path);
	state->chooser = gui_file_chooser_request(state->bus, &options,
		cfg_choose_done, state);
	if (!state->chooser) {
		state->chooser_path[0] = 0;
		return -1;
	}
	result->value = ipcbus_value_bool(true);
	return result->value ? 0 : (errno = ENOMEM, -1);
}

static const script_api cfg_apis[] = {
	{"cfg.list", "ss", 'v', cfg_list},
	{"cfg.get", "ss", 'v', cfg_get},
	{"cfg.rows", "ss", 'v', cfg_rows},
	{"cfg.export", "sss", 'v', cfg_export},
	{"cfg.save", "sss", '-', cfg_save},
	{"cfg.refresh", "", '-', cfg_refresh},
	{"cfg.poll", "", 'v', cfg_poll},
	{"cfg.status", "", 'v', cfg_status},
	{"cfg.choose", "s", 'v', cfg_choose},
};

static void cfg_fini(void *opaque)
{
	struct cfg_state *state = opaque;

	if (!state)
		return;
	if (state->chooser)
		(void)gui_file_chooser_cancel(state->chooser);
	if (state->bus_watch && state->host && state->host->unwatch_fd)
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
	if (state->subscription >= 0)
		(void)ipcbus_close(state->subscription);
	confmgr_model_destroy(&state->model);
	if (state->bus >= 0)
		ipcbus_destroy(state->bus);
	free(state);
}

int aux_app_native_init(const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out, void **opaque_out)
{
	struct cfg_state *state;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	state = calloc(1, sizeof(*state));
	if (!state)
		return errno = ENOMEM, -1;
	state->bus = ipcbus_create();
	state->subscription = -1;
	state->host = host;
	confmgr_model_init(&state->model);
	if (host->register_apis(host->ctx, cfg_apis,
			sizeof(cfg_apis) / sizeof(*cfg_apis), state) < 0) {
		int error = errno;

		cfg_fini(state);
		errno = error;
		return -1;
	}
	if (fini_out)
		*fini_out = cfg_fini;
	if (opaque_out)
		*opaque_out = state;
	return 0;
}
