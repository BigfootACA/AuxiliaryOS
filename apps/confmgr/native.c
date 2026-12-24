/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the shared configuration manager model. */

#include <atomic-write.h>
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
	/* The file picked in the chooser, until it is saved or given up. */
	int chooser_fd;
	char chooser_path[GUI_FILE_CHOOSER_PATH_MAX];
};

static struct cfg_state *cfg_data(struct script *script)
{
	return script_call_data(script);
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

static void cfg_changed(int bus, int watch, const ipcbus_message *message,
	void *opaque)
{
	struct cfg_state *state = opaque;

	(void)bus;
	(void)watch;
	if (state && message && conf_changed(message, "/"))
		state->dirty = true;
}

/* Leaves the model as it is: the next call that needs the bus connects again. */
static void cfg_disconnect(struct cfg_state *state)
{
	if (state->chooser)
		(void)gui_file_chooser_cancel(state->chooser);
	state->chooser = NULL;
	/* A dead descriptor stays readable: stop watching it. */
	if (state->bus_watch && state->host && state->host->unwatch_fd)
		(void)state->host->unwatch_fd(state->host->ctx, state->bus_watch);
	state->bus_watch = 0;
	/* The subscription goes with its bus. */
	if (state->bus >= 0)
		ipcbus_destroy(state->bus);
	state->bus = -1;
	state->subscription = -1;
}

/* The descriptor is watched even without a subscription: chooser replies come on it. */
static int cfg_ready(struct cfg_state *state)
{
	if (!state)
		return errno = EINVAL, -1;
	if (state->bus < 0) {
		state->bus = ipcbus_create();
		if (state->bus < 0)
			return -1;
		state->live_updates_failed = false;
	}
	if (state->subscription < 0) {
		state->subscription = conf_watch(state->bus, CONF_NAMESPACE_SYSTEM,
			cfg_changed, state);
		if (state->subscription < 0)
			state->live_updates_failed = true;
	}
	if (!state->bus_watch && state->host && state->host->watch_fd &&
	    state->host->watch_fd(state->host->ctx, state->bus,
		    POLLIN | POLLHUP | POLLERR, "on_cfg_fd", state, &state->bus_watch) < 0)
		state->live_updates_failed = true;
	return 0;
}

static int cfg_load(struct cfg_state *state)
{
	/* What was read stays on show without the service, as in the C view. */
	if (state->loaded)
		return 0;
	if (cfg_ready(state) < 0)
		return -1;
	if (confmgr_model_load(&state->model, state->bus) < 0)
		return -1;
	state->loaded = true;
	return 0;
}

/* The script draws the symbol the C view gives a node of this kind. */
static const char *node_icon(confmgr_kind kind)
{
	switch (kind) {
	case CONFMGR_DIRECTORY:
		return "directory";
	case CONFMGR_LIST:
		return "list";
	case CONFMGR_SECRET:
		return "secret";
	case CONFMGR_BOOL:
		return "bool";
	case CONFMGR_INVALID:
		return "invalid";
	default:
		return "file";
	}
}

static ipcbus_value *cfg_node_map(const confmgr_node *node)
{
	ipcbus_value *item = ipcbus_value_map();
	char text[192];

	if (!item)
		return NULL;
	if (confmgr_node_text(node, text, sizeof(text)) < 0)
		text[0] = '\0';
	if (map_set_string(item, "name", node->name) < 0 ||
	    map_set_string(item, "path", node->path) < 0 ||
	    map_set_string(item, "kindName", confmgr_kind_name(node->kind)) < 0 ||
	    map_set_bool(item, "branch", node->kind == CONFMGR_DIRECTORY) < 0 ||
	    map_set_bool(item, "secret", node->secret || node->kind == CONFMGR_SECRET) < 0 ||
	    map_set_bool(item, "unavailable", node->unavailable) < 0 ||
	    map_set_int(item, "children", node->count) < 0 ||
	    map_set_string(item, "preview", text) < 0 ||
	    map_set_string(item, "icon", node_icon(node->kind)) < 0) {
		ipcbus_value_free(item);
		return NULL;
	}
	return item;
}

static int rows_append(ipcbus_value *array, const confmgr_node *node)
{
	ipcbus_value *item = cfg_node_map(node);

	if (!item)
		return -1;
	return ipcbus_value_append(array, item) ? -1 : 0;
}

/*
 * The members of dir, folders first, or with a search every match below the root.
 * The selected node comes back while the tree still has it.
 */
static int cfg_rows(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *dir, *search, *selected;
	const confmgr_node *node, *kept;
	ipcbus_value *out, *array;

	(void)count;
	dir = ipcbus_value_as_string(args[0].value, NULL);
	search = ipcbus_value_as_string(args[1].value, NULL);
	selected = ipcbus_value_as_string(args[2].value, NULL);
	if (!dir || !search || !selected)
		return errno = EINVAL, -1;
	if (cfg_load(state) < 0 || confmgr_model_search(&state->model, search) < 0)
		return -1;
	node = confmgr_model_node(&state->model, dir);
	if (!node || node->kind != CONFMGR_DIRECTORY)
		node = state->model.root;
	out = ipcbus_value_map();
	array = ipcbus_value_array();
	if (!out || !array)
		goto oom;
	if (search[0]) {
		for (size_t i = 0; i < state->model.row_count; i++)
			if (rows_append(array, state->model.rows[i]) < 0)
				goto oom;
	} else {
		for (int folders = 1; node && folders >= 0; folders--)
			for (size_t i = 0; i < node->count; i++)
				if ((node->children[i]->kind == CONFMGR_DIRECTORY) == !!folders &&
				    rows_append(array, node->children[i]) < 0)
					goto oom;
	}
	if (map_set_string(out, "dir", node ? node->path : "/") < 0 ||
	    map_set_string(out, "secretError", state->model.secret_error ?
		    strerror(state->model.secret_error) : "") < 0 ||
	    map_set_int(out, "secretErrno", state->model.secret_error) < 0 ||
	    map_set_int(out, "matches", (int64_t)state->model.row_count) < 0)
		goto oom;
	kept = selected[0] ? confmgr_model_node(&state->model, selected) : NULL;
	if (kept && map_set_take(out, "selected", cfg_node_map(kept)) < 0)
		goto oom;
	if (map_set_take(out, "rows", array) < 0) {
		array = NULL;
		goto oom;
	}
	result->value = out;
	return 0;
oom:
	ipcbus_value_free(array);
	ipcbus_value_free(out);
	return errno = ENOMEM, -1;
}

static int cfg_get(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *path;
	const confmgr_node *node;
	char *text;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path)
		return errno = EINVAL, -1;
	if (cfg_load(state) < 0)
		return -1;
	node = confmgr_model_node(&state->model, path);
	if (!node)
		return errno = ENOENT, -1;
	if (node->secret || node->kind == CONFMGR_SECRET)
		return errno = EACCES, -1;
	if (node->unavailable)
		return errno = ENODATA, -1;
	text = confmgr_node_full_text(node);
	if (!text)
		return -1;
	result->value = ipcbus_value_string(text);
	free(text);
	return result->value ? 0 : (errno = ENOMEM, -1);
}

static void cfg_chooser_discard(struct cfg_state *state)
{
	if (state->chooser_fd >= 0)
		close(state->chooser_fd);
	state->chooser_fd = -1;
	state->chooser_path[0] = 0;
}

static int cfg_discard(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (state->chooser)
		(void)gui_file_chooser_cancel(state->chooser);
	state->chooser = NULL;
	cfg_chooser_discard(state);
	return 0;
}

/* Saving from here would skip the confirmation: only tell the script the choice. */
static void cfg_choose_done(void *opaque, int error,
	const gui_file_chooser_result *result)
{
	struct cfg_state *state = opaque;
	char message[128] = "";

	state->chooser = NULL;
	if (error == ECANCELED)
		return;
	if (!error && (!result || result->count != 1U))
		error = EPROTO;
	if (!error) {
		const gui_file_chooser_file *file = &result->files[0];

		if (file->dirfd >= 0)
			close(file->dirfd);
		if (file->fd < 0 || !file->path[0]) {
			error = EACCES;
			if (file->fd >= 0)
				close(file->fd);
		} else {
			cfg_chooser_discard(state);
			state->chooser_fd = file->fd;
			snprintf(state->chooser_path, sizeof(state->chooser_path), "%s",
				file->path);
		}
	}
	if (error)
		snprintf(message, sizeof(message), "!%d %s", error, strerror(error));
	if (state->host && state->host->emit_event)
		(void)state->host->emit_event(state->host->ctx, "on_cfg_choose",
			NULL, "chooser", error ? message : state->chooser_path);
}

static int cfg_choose(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	static const char *const filters[] = {"\\.json$", ".*"};
	struct cfg_state *state = cfg_data(script);
	struct gui_file_chooser_options options = {
		.mode = GUI_FILE_CHOOSER_SAVE,
		.current_folder = "/run",
		.current_name = "config.json",
		.filters = filters,
		.filter_count = 2,
		.package = "org.auxiliaryos.confmgr",
		.writable = true,
	};

	(void)count;
	(void)result;
	options.title = ipcbus_value_as_string(args[0].value, NULL);
	if (!options.title)
		return errno = EINVAL, -1;
	if (cfg_ready(state) < 0)
		return -1;
	if (state->chooser)
		return errno = EBUSY, -1;
	state->chooser = gui_file_chooser_request(state->bus, &options,
		cfg_choose_done, state);
	return state->chooser ? 0 : -1;
}

static int cfg_save_chosen(struct cfg_state *state, const char *node)
{
	char *text = NULL;
	size_t length;
	int rc, error;

	if (confmgr_model_file_text(&state->model, state->bus, node, &text, &length) < 0)
		return -1;
	rc = user_replace_contents(state->chooser_fd, text, length);
	error = errno;
	free(text);
	errno = error;
	return rc;
}

static int cfg_save(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *node, *file;
	int rc, error;
	bool chosen;

	(void)count;
	(void)result;
	node = ipcbus_value_as_string(args[0].value, NULL);
	file = ipcbus_value_as_string(args[1].value, NULL);
	if (!node || !node[0] || !file || !file[0])
		return errno = EINVAL, -1;
	/* A chosen file has only its name here. */
	chosen = state->chooser_fd >= 0 && !strcmp(file, state->chooser_path);
	if (!chosen && !confmgr_file_path_valid(file))
		return -1;
	if (cfg_load(state) < 0 || cfg_ready(state) < 0)
		return -1;
	if (chosen)
		rc = cfg_save_chosen(state, node);
	else
		rc = confmgr_model_save_file(&state->model, state->bus, node, file);
	error = errno;
	cfg_chooser_discard(state);
	errno = error;
	return rc;
}

static int cfg_refresh(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (cfg_ready(state) < 0)
		return -1;
	state->dirty = false;
	if (confmgr_model_load(&state->model, state->bus) < 0)
		return -1;
	state->loaded = true;
	return 0;
}

/*
 * Takes what the bus sent, and reloads the tree when the configuration changed.
 * While the script holds, a change waits: an open page keeps what it shows.
 */
static int cfg_sync(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	ipcbus_value *out;
	bool changed = false, lost = false;
	int64_t hold;
	int error = 0;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &hold))
		return errno = EINVAL, -1;
	/* Without a connection nothing can have come; calls that need one make it. */
	if (state->bus >= 0 &&
	    ipcbus_poll(state->bus, 0) < 0 && errno != EINTR && errno != EAGAIN) {
		error = errno;
		lost = true;
		cfg_disconnect(state);
		state->live_updates_failed = true;
	}
	if (state->dirty && !hold && state->bus >= 0) {
		state->dirty = false;
		if (confmgr_model_load(&state->model, state->bus) < 0) {
			error = errno;
		} else {
			state->loaded = true;
			changed = true;
		}
	}
	out = ipcbus_value_map();
	if (!out || map_set_bool(out, "changed", changed) < 0 ||
	    map_set_bool(out, "live", !state->live_updates_failed) < 0 ||
	    map_set_bool(out, "lost", lost) < 0 ||
	    map_set_string(out, "error", error ? strerror(error) : "") < 0) {
		ipcbus_value_free(out);
		return errno = ENOMEM, -1;
	}
	result->value = out;
	return 0;
}

static const script_api cfg_apis[] = {
	{"cfg.rows", "sss", 'v', cfg_rows},
	{"cfg.get", "s", 'v', cfg_get},
	{"cfg.choose", "s", '-', cfg_choose},
	{"cfg.save", "ss", '-', cfg_save},
	{"cfg.discard", "", '-', cfg_discard},
	{"cfg.refresh", "", '-', cfg_refresh},
	{"cfg.sync", "i", 'v', cfg_sync},
};

static void cfg_fini(void *opaque)
{
	struct cfg_state *state = opaque;

	if (!state)
		return;
	cfg_disconnect(state);
	cfg_chooser_discard(state);
	confmgr_model_destroy(&state->model);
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
	state->chooser_fd = -1;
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