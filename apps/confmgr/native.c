/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native bridge for the shared configuration manager model. */

#include <conf.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <confmgr/model.h>

struct cfg_state {
	int bus;
	confmgr_model model;
	char namespace_name[CONF_NAMESPACE_NAME_MAX];
	bool loaded;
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

static int map_set_value_take(ipcbus_value *map, const char *key,
	ipcbus_value **value)
{
	if (!*value || ipcbus_value_set(map, key, *value) < 0)
		return -1;
	*value = NULL;
	return 0;
}

static int kind_from_name(const char *name, confmgr_kind *kind)
{
	static const struct {
		const char *name;
		confmgr_kind kind;
	} kinds[] = {
		{ "bool", CONFMGR_BOOL },
		{ "boolean", CONFMGR_BOOL },
		{ "integer", CONFMGR_INTEGER },
		{ "number", CONFMGR_NUMBER },
		{ "string", CONFMGR_STRING },
		{ "list", CONFMGR_LIST },
	};

	if (!name || !kind)
		return errno = EINVAL, -1;
	for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++)
		if (!strcmp(name, kinds[i].name)) {
			*kind = kinds[i].kind;
			return 0;
		}
	errno = EOPNOTSUPP;
	return -1;
}

static int cfg_switch_namespace(struct cfg_state *state, const char *name)
{
	if (!name || !name[0])
		return errno = EINVAL, -1;
	if (!state->loaded || strcmp(name, state->namespace_name)) {
		if (confmgr_model_set_namespace(&state->model, name) < 0)
			return -1;
		if (confmgr_model_load(&state->model, state->bus) < 0)
			return -1;
		snprintf(state->namespace_name, sizeof(state->namespace_name), "%s", name);
		state->loaded = true;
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
	    map_set_string(item, "preview", text) < 0) {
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
	if (cfg_switch_namespace(state, ns) < 0)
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
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	node = confmgr_model_node(&state->model, path);
	if (!node)
		return errno = ENOENT, -1;
	if (node->secret)
		return errno = EACCES, -1;
	if (!node->value)
		return errno = ENODATA, -1;
	result->value = script_tree_clone(node->value);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int cfg_set(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path, *kind_name_text, *text;
	confmgr_kind kind;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	kind_name_text = ipcbus_value_as_string(args[2].value, NULL);
	text = ipcbus_value_as_string(args[3].value, NULL);
	if (!ns || !path || !kind_name_text || !text)
		return errno = EINVAL, -1;
	if (cfg_switch_namespace(state, ns) < 0 ||
	    kind_from_name(kind_name_text, &kind) < 0)
		return -1;
	return confmgr_model_set_value(&state->model, state->bus, path, kind, text);
}

static int cfg_add(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *parent, *name, *kind_name_text, *text;
	confmgr_kind kind;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	parent = ipcbus_value_as_string(args[1].value, NULL);
	name = ipcbus_value_as_string(args[2].value, NULL);
	kind_name_text = ipcbus_value_as_string(args[3].value, NULL);
	text = ipcbus_value_as_string(args[4].value, NULL);
	if (!ns || !parent || !name || !kind_name_text || !text)
		return errno = EINVAL, -1;
	if (cfg_switch_namespace(state, ns) < 0 ||
	    kind_from_name(kind_name_text, &kind) < 0)
		return -1;
	return confmgr_model_add(&state->model, state->bus, parent, name, kind, text);
}

static int cfg_delete(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !path)
		return errno = EINVAL, -1;
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	return confmgr_model_delete(&state->model, state->bus, path);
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
	if (cfg_switch_namespace(state, ns) < 0 ||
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
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	if (confmgr_model_export(&state->model, state->bus, path, format, &text) < 0)
		return -1;
	result->value = ipcbus_value_string(text);
	free(text);
	if (!result->value)
		return errno = ENOMEM, -1;
	return 0;
}

static int cfg_import(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	const char *ns, *path, *format, *text;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	format = ipcbus_value_as_string(args[2].value, NULL);
	text = ipcbus_value_as_string(args[3].value, NULL);
	if (!ns || !path || !format || !text)
		return errno = EINVAL, -1;
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	return confmgr_model_import(&state->model, state->bus, path, format, text);
}

static int cfg_load(struct script *script, script_value *args, size_t count,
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
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	return confmgr_model_load_path(&state->model, state->bus, file, path);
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
	if (cfg_switch_namespace(state, ns) < 0)
		return -1;
	return confmgr_model_save_file(&state->model, state->bus, path, file);
}

static int cfg_namespaces(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);
	ipcbus_value *names = NULL;

	(void)args;
	(void)count;
	if (conf_namespace_list(state->bus, &names) < 0)
		return -1;
	result->value = names;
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
	if (!out || map_set_string(out, "namespace", state->namespace_name) < 0 ||
	    map_set_int(out, "secretError", state->model.secret_error) < 0)
		return ipcbus_value_free(out), errno = ENOMEM, -1;
	result->value = out;
	return 0;
}

static int cfg_refresh(struct script *script, script_value *args, size_t count,
	script_value *result)
{
	struct cfg_state *state = cfg_data(script);

	(void)args;
	(void)count;
	(void)result;
	if (!state->namespace_name[0])
		snprintf(state->namespace_name, sizeof(state->namespace_name), "%s",
			CONF_NAMESPACE_SYSTEM);
	if (confmgr_model_set_namespace(&state->model, state->namespace_name) < 0)
		return -1;
	state->loaded = false;
	return cfg_switch_namespace(state, state->namespace_name);
}

static const script_api cfg_apis[] = {
	{"cfg.list", "ss", 'v', cfg_list},
	{"cfg.get", "ss", 'v', cfg_get},
	{"cfg.set", "ssss", '-', cfg_set},
	{"cfg.add", "sssss", '-', cfg_add},
	{"cfg.delete", "ss", '-', cfg_delete},
	{"cfg.rows", "ss", 'v', cfg_rows},
	{"cfg.export", "sss", 'v', cfg_export},
	{"cfg.import", "ssss", '-', cfg_import},
	{"cfg.load", "sss", '-', cfg_load},
	{"cfg.save", "sss", '-', cfg_save},
	{"cfg.namespaces", "", 'v', cfg_namespaces},
	{"cfg.status", "", 'v', cfg_status},
	{"cfg.refresh", "", '-', cfg_refresh},
};

static void cfg_fini(void *opaque)
{
	struct cfg_state *state = opaque;

	if (!state)
		return;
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
	confmgr_model_init(&state->model);
	snprintf(state->namespace_name, sizeof(state->namespace_name), "%s",
		CONF_NAMESPACE_SYSTEM);
	if (state->bus < 0 || host->register_apis(host->ctx, cfg_apis,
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
