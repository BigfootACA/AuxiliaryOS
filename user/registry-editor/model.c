// SPDX-License-Identifier: LGPL-3.0-or-later

#include "model.h"
#include "value.h"
#include "../file-stamp.h"
#include <ctype.h>
#include <errno.h>
#include <ipcbus.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define REG_MAX_DEPTH 512U
#define REG_PAGE 128U
#define REG_MAX_MATCHES 500U
#define REG_MAX_NODES 200000U

struct search_match {
	char *path, *name;
	const char *type;
	char summary[192];
};

struct search_job {
	char *path, *needle;
	struct search_match *matches;
	size_t count, nodes;
	bool truncated;
	int error;
	hive_node_h ancestors[REG_MAX_DEPTH];
};

static const struct aux_app_native_host *native_host;
static struct search_job *search_job;
static atomic_bool search_cancel;

static const char *map_string(const ipcbus_value *map, const char *name)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);

	return value ? ipcbus_value_as_string(value, NULL) : NULL;
}

static int64_t map_number(const ipcbus_value *map, const char *name, int64_t fallback)
{
	const ipcbus_value *value = ipcbus_value_get(map, name);
	int64_t number;

	return value && ipcbus_value_as_int(value, &number) ? number : fallback;
}

/* Both containers take the item and free it themselves when they fail. */
static int map_set(ipcbus_value *map, const char *name, ipcbus_value *item)
{
	return ipcbus_value_set(map, name, item) ? (errno = ENOMEM, -1) : 0;
}

static int array_add(ipcbus_value *array, ipcbus_value *item)
{
	return ipcbus_value_append(array, item) ? (errno = ENOMEM, -1) : 0;
}

static int map_set_string(ipcbus_value *map, const char *name, const char *value)
{
	ipcbus_value *item;

	errno = 0;
	item = ipcbus_value_string(value ? value : "");
	/* Only valid UTF-8 makes a string: do not report that as no memory. */
	if (!item)
		return errno = errno ? errno : EILSEQ, -1;
	return map_set(map, name, item);
}

static int map_set_int(ipcbus_value *map, const char *name, int64_t value)
{
	return map_set(map, name, ipcbus_value_int(value));
}

static int map_set_bool(ipcbus_value *map, const char *name, bool value)
{
	return map_set(map, name, ipcbus_value_bool(value));
}

static int add_value_map(ipcbus_value *array, hive_h *hive, hive_value_h value)
{
	ipcbus_value *item = NULL;
	char summary[192] = "";
	char *name;
	hive_type type;
	size_t length = 0;

	name = hivex_value_key(hive, value);
	if (!name || hivex_value_type(hive, value, &type, &length) < 0)
		goto fail;
	registry_value_summary(hive, value, type, summary, sizeof(summary));
	item = ipcbus_value_map();
	if (!item || map_set_string(item, "name", name) < 0 ||
	    map_set_int(item, "type", type) < 0 ||
	    map_set_string(item, "type_name", regedit_type_name(type)) < 0 ||
	    map_set_string(item, "summary", summary) < 0)
		goto fail;
	free(name);
	return array_add(array, item);
fail:
	free(name);
	ipcbus_value_free(item);
	return -1;
}

static int reg_list_key(struct script *script, script_value *args,
			size_t count, script_value *result)
{
	const char *path, *key;
	regedit_hive hive = {0};
	hive_node_h node;
	hive_node_h *children = NULL;
	hive_value_h *values = NULL;
	ipcbus_value *map = NULL, *keys = NULL, *items = NULL;
	char stamp[160];
	size_t total = 0, page = 0;
	int64_t wanted = 0;
	int saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	key = ipcbus_value_as_string(args[1].value, NULL);
	ipcbus_value_as_int(args[2].value, &wanted);
	if (!path || !*path || !key || wanted < 0)
		return errno = EINVAL, -1;
	/* Taken before the hive is read, so a change while reading is noticed. */
	if (user_file_stamp(path, stamp, sizeof(stamp)) < 0 ||
	    regedit_open(&hive, path, true) < 0)
		return -1;
	node = regedit_node(&hive, key, false);
	if (!node)
		goto fail;
	map = ipcbus_value_map();
	keys = ipcbus_value_array();
	items = ipcbus_value_array();
	if (!map || !keys || !items)
		goto fail;
	children = hivex_node_children(hive.hive, node);
	if (!children)
		goto fail;
	while (children[total])
		total++;
	page = (size_t)wanted < total ? (size_t)wanted : 0;
	for (size_t i = page; i < total && i - page < REG_PAGE; i++) {
		char *name = hivex_node_name(hive.hive, children[i]);
		int added = name ? array_add(keys, ipcbus_value_string(name)) : -1;

		free(name);
		if (added < 0)
			goto fail;
	}
	values = hivex_node_values(hive.hive, node);
	if (!values)
		goto fail;
	for (size_t i = 0; values[i]; i++)
		if (add_value_map(items, hive.hive, values[i]) < 0)
			goto fail;
	if (map_set_string(map, "stamp", stamp) < 0 ||
	    map_set_int(map, "total", (int64_t)total) < 0 ||
	    map_set_int(map, "page", (int64_t)page) < 0 ||
	    map_set_bool(map, "recovery", hive.recovery) < 0 ||
	    map_set_bool(map, "logs", hive.logs) < 0)
		goto fail;
	saved = map_set(map, "subkeys", keys);
	keys = NULL;
	if (saved < 0)
		goto fail;
	saved = map_set(map, "values", items);
	items = NULL;
	if (saved < 0)
		goto fail;
	result->value = map;
	free(children);
	free(values);
	regedit_close(&hive);
	return 0;
fail:
	saved = errno;
	free(children);
	free(values);
	ipcbus_value_free(keys);
	ipcbus_value_free(items);
	ipcbus_value_free(map);
	regedit_close(&hive);
	errno = saved;
	return -1;
}

static int reg_value_get(struct script *script, script_value *args,
			 size_t count, script_value *result)
{
	const char *path, *key, *name;
	regedit_hive hive = {0};
	regedit_data data = {0};
	hive_node_h node;
	hive_value_h value;
	ipcbus_value *map = NULL;
	char stamp[160];
	char *text = NULL;
	hive_type type;
	int64_t base = REGISTRY_BASE_DECIMAL;
	bool editable;
	int saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	key = ipcbus_value_as_string(args[1].value, NULL);
	name = ipcbus_value_as_string(args[2].value, NULL);
	ipcbus_value_as_int(args[3].value, &base);
	if (!path || !*path || !key || !name)
		return errno = EINVAL, -1;
	if (user_file_stamp(path, stamp, sizeof(stamp)) < 0 ||
	    regedit_open(&hive, path, true) < 0)
		return -1;
	node = regedit_node(&hive, key, false);
	if (!node)
		goto fail;
	value = hivex_node_get_value(hive.hive, node, name);
	if (!value) {
		errno = ENOENT;
		goto fail;
	}
	if (hivex_value_type(hive.hive, value, &type, NULL) < 0 ||
	    regedit_get_value(&hive, key, name, &data) < 0)
		goto fail;
	editable = !hive.recovery &&
		registry_value_editable(path, key, name, (registry_number_base)base);
	/* What cannot be written back as it is shows as bytes, read only. */
	text = editable ? registry_value_edit_text(hive.hive, value, type,
			(registry_number_base)base) :
		registry_binary_text(data.data, data.length);
	map = ipcbus_value_map();
	if (!text || !map || map_set_string(map, "name", name) < 0 ||
	    map_set_int(map, "type", type) < 0 ||
	    map_set_string(map, "type_name", regedit_type_name(type)) < 0 ||
	    map_set_string(map, "text", text) < 0 ||
	    map_set_bool(map, "numeric", registry_numeric_type(type)) < 0 ||
	    map_set_bool(map, "editable", editable) < 0 ||
	    map_set_string(map, "stamp", stamp) < 0)
		goto fail;
	result->value = map;
	free(text);
	regedit_data_free(&data);
	regedit_close(&hive);
	return 0;
fail:
	saved = errno;
	free(text);
	regedit_data_free(&data);
	ipcbus_value_free(map);
	regedit_close(&hive);
	errno = saved;
	return -1;
}

static int reg_convert(struct script *script, script_value *args,
		       size_t count, script_value *result)
{
	const char *text;
	int64_t type = 0, from = 0, to = 0;
	uint64_t number;
	char *converted;
	(void)script;
	(void)count;

	ipcbus_value_as_int(args[0].value, &type);
	ipcbus_value_as_int(args[1].value, &from);
	ipcbus_value_as_int(args[2].value, &to);
	text = ipcbus_value_as_string(args[3].value, NULL);
	if (!text || !registry_numeric_type((hive_type)type))
		return errno = EINVAL, -1;
	if (registry_parse_number(text,
		registry_base_value((registry_number_base)from), &number) < 0)
		return -1;
	if (type != hive_t_REG_QWORD && number > UINT32_MAX)
		return errno = ERANGE, -1;
	converted = registry_number_text(number, (registry_number_base)to,
		type == hive_t_REG_QWORD);
	if (!converted)
		return errno = EINVAL, -1;
	result->value = ipcbus_value_string(converted);
	free(converted);
	return result->value ? 0 : -1;
}

static bool same_file(const char *first, const char *second)
{
	struct stat a, b;

	return stat(first, &a) == 0 && stat(second, &b) == 0 &&
		a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

/* An export must not replace the hive or the logs beside it. */
static int check_export(const char *path, const char *file, bool overwrite)
{
	char *log;
	bool own = same_file(path, file);

	for (unsigned int i = 1; !own && i <= 2; i++) {
		if (asprintf(&log, "%s.LOG%u", path, i) < 0)
			return -1;
		own = same_file(log, file);
		free(log);
	}
	if (own)
		return errno = EINVAL, -1;
	if (!overwrite && access(file, F_OK) == 0)
		return errno = EEXIST, -1;
	return 0;
}

static int apply_value(const char *path, regedit_hive *hive,
		       const ipcbus_value *options, const char *key)
{
	const char *old_name = map_string(options, "old_name");
	const char *name = map_string(options, "name");
	const char *text = map_string(options, "text");
	int64_t type = hive_t_REG_SZ;
	registry_number_base base = (registry_number_base)map_number(options,
		"base", REGISTRY_BASE_DECIMAL);

	if (!name)
		return errno = EINVAL, -1;
	if (old_name) {
		hive_node_h node = regedit_node(hive, key, false);
		hive_value_h value;
		hive_type stored;

		if (!node)
			return -1;
		value = hivex_node_get_value(hive->hive, node, old_name);
		if (!value)
			return errno = ENOENT, -1;
		if (hivex_value_type(hive->hive, value, &stored, NULL) < 0)
			return -1;
		type = stored;
		if (text && !registry_value_editable(path, key, old_name, base)) {
			char *current = registry_value_edit_text(hive->hive, value,
				stored, base);
			bool same = current && !strcmp(current, text);

			free(current);
			if (!same)
				return errno = EPERM, -1;
			text = NULL;
		}
	}
	return registry_value_store(hive, key, old_name, name, (hive_type)type,
		base, text);
}

static int reg_apply(struct script *script, script_value *args,
		     size_t count, script_value *result)
{
	const char *path, *operation, *key, *name, *file, *prefix, *expected;
	const ipcbus_value *options;
	regedit_hive hive = {0};
	char stamp[160];
	bool export_file, import_file;
	bool overwrite = false, durable = true;
	int rc = -1, saved;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	operation = ipcbus_value_as_string(args[1].value, NULL);
	options = args[2].value;
	if (!path || !*path || !operation ||
	    !options || ipcbus_value_type(options) != IPCBUS_TYPE_MAP)
		return errno = EINVAL, -1;
	export_file = !strcmp(operation, "export");
	import_file = !strcmp(operation, "import");
	key = import_file ? "" : map_string(options, "key");
	file = map_string(options, "file");
	prefix = map_string(options, "prefix");
	if (!key || ((export_file || import_file) &&
	    (!file || !*file || !prefix || !*prefix)))
		return errno = EINVAL, -1;
	/* The script shows what it read; a changed file is read again first. */
	expected = map_string(options, "stamp");
	if (regedit_open(&hive, path, export_file) < 0)
		return -1;
	/*
	 * Checked after reading: what was read is then what was shown, and the
	 * commit refuses a change made from here on.
	 */
	if (!export_file) {
		if (user_file_stamp(path, stamp, sizeof(stamp)) < 0)
			goto done;
		if (!expected || strcmp(stamp, expected)) {
			errno = ESTALE;
			goto done;
		}
	}
	if (!export_file && hive.recovery) {
		errno = EROFS;
		goto done;
	}
	if ((export_file || import_file) && regedit_set_prefix(&hive, prefix) < 0)
		goto done;
	if (export_file) {
		ipcbus_value_as_bool(ipcbus_value_get(options, "overwrite"), &overwrite);
		if (check_export(path, file, overwrite) < 0)
			goto done;
		rc = regedit_export(&hive, key, file);
		goto done;
	}
	if (import_file) {
		rc = regedit_import(&hive, file, key);
	} else if (!strcmp(operation, "mkdir")) {
		if (regedit_node(&hive, key, false))
			errno = EEXIST;
		else
			rc = regedit_mkdir(&hive, key);
	} else if (!strcmp(operation, "delete-key")) {
		rc = regedit_delete_key(&hive, key);
	} else if (!strcmp(operation, "delete-value")) {
		name = map_string(options, "name");
		if (name)
			rc = regedit_delete_value(&hive, key, name);
		else
			errno = EINVAL;
	} else if (!strcmp(operation, "save-value")) {
		rc = apply_value(path, &hive, options, key);
	} else {
		errno = EINVAL;
	}
	/* Nothing is written when the operation changed nothing. */
	if (rc == 0) {
		bool pending = hive.dirty;

		rc = regedit_commit(&hive);
		/* A replaced file which could not be flushed is still a change. */
		if (rc < 0 && pending && !hive.dirty)
			rc = 0, durable = false;
	}
done:
	saved = errno;
	regedit_close(&hive);
	errno = saved;
	if (rc < 0)
		return -1;
	result->value = ipcbus_value_bool(durable);
	return result->value ? 0 : -1;
}

static int reg_permissions(struct script *script, script_value *args,
			   size_t count, script_value *result)
{
	const char *path;
	struct stat status;
	ipcbus_value *map;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !*path || stat(path, &status) < 0)
		return -1;
	map = ipcbus_value_map();
	if (!map || map_set_bool(map, "readable", access(path, R_OK) == 0) < 0 ||
	    map_set_bool(map, "writable", access(path, W_OK) == 0) < 0) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static bool contains_ci(const char *text, const char *needle)
{
	size_t length = strlen(needle);

	for (; *text; text++) {
		size_t i;

		for (i = 0; i < length && text[i]; i++)
			if (tolower((unsigned char)text[i]) !=
			    tolower((unsigned char)needle[i]))
				break;
		if (i == length)
			return true;
	}
	return false;
}

static int search_add(struct search_job *job, const char *path, const char *name,
		      const char *type, const char *summary)
{
	struct search_match *next, *match;

	if (job->count == REG_MAX_MATCHES) {
		job->truncated = true;
		return 0;
	}
	next = realloc(job->matches, (job->count + 1) * sizeof(*next));
	if (!next)
		return -1;
	job->matches = next;
	match = &next[job->count];
	memset(match, 0, sizeof(*match));
	match->path = strdup(path);
	match->name = name ? strdup(name) : NULL;
	match->type = type;
	snprintf(match->summary, sizeof(match->summary), "%s", summary);
	job->count++;
	return match->path && (!name || match->name) ? 0 : -1;
}

static int search_node(struct search_job *job, hive_h *hive, hive_node_h node,
		       const char *path, unsigned int depth)
{
	hive_node_h *children;
	hive_value_h *values;
	int result = 0;

	if (depth >= REG_MAX_DEPTH)
		return errno = ELOOP, -1;
	for (unsigned int i = 0; i < depth; i++)
		if (job->ancestors[i] == node)
			return errno = ELOOP, -1;
	job->ancestors[depth] = node;
	if (atomic_load(&search_cancel))
		return errno = ECANCELED, -1;
	if (++job->nodes > REG_MAX_NODES || job->truncated) {
		job->truncated = true;
		return 0;
	}
	if (contains_ci(path, job->needle) &&
	    search_add(job, path, NULL, NULL, "") < 0)
		return -1;
	values = hivex_node_values(hive, node);
	if (!values)
		return -1;
	for (size_t i = 0; !result && values[i] && !job->truncated; i++) {
		char *name = hivex_value_key(hive, values[i]);
		char *text = NULL;
		char summary[192] = "";
		hive_type type;
		size_t length;

		if (!name || hivex_value_type(hive, values[i], &type, &length) < 0) {
			result = -1;
		} else {
			/* A value that does not decode is matched by name only. */
			text = registry_value_edit_text(hive, values[i], type,
				REGISTRY_BASE_DECIMAL);
			if (contains_ci(name, job->needle) ||
			    (text && contains_ci(text, job->needle))) {
				registry_value_summary(hive, values[i], type,
					summary, sizeof(summary));
				result = search_add(job, path, name,
					regedit_type_name(type), summary);
			}
		}
		free(name);
		free(text);
	}
	free(values);
	if (result)
		return -1;
	children = hivex_node_children(hive, node);
	if (!children)
		return -1;
	for (size_t i = 0; !result && children[i] && !job->truncated; i++) {
		char *name = hivex_node_name(hive, children[i]);
		char *child_path = NULL;

		if (!name || (path[0] ? asprintf(&child_path, "%s\\%s", path, name) :
			      asprintf(&child_path, "%s", name)) < 0)
			result = -1;
		else
			result = search_node(job, hive, children[i], child_path, depth + 1);
		free(name);
		free(child_path);
	}
	free(children);
	return result;
}

static void search_free(void)
{
	if (!search_job)
		return;
	for (size_t i = 0; i < search_job->count; i++) {
		free(search_job->matches[i].path);
		free(search_job->matches[i].name);
	}
	free(search_job->matches);
	free(search_job->path);
	free(search_job->needle);
	free(search_job);
	search_job = NULL;
}

static int search_work(void *opaque, char **result, size_t *length)
{
	struct search_job *job = opaque;
	regedit_hive hive = {0};
	int rc, saved;

	*result = NULL;
	*length = 0;
	if (regedit_open(&hive, job->path, true) < 0) {
		job->error = errno ? errno : EIO;
		return -1;
	}
	rc = search_node(job, hive.hive, hivex_root(hive.hive), "", 0);
	saved = errno;
	if (rc < 0)
		job->error = saved ? saved : EIO;
	regedit_close(&hive);
	errno = saved;
	return rc;
}

/* One search at a time; search_take frees it when it has finished. */
static int reg_search(struct script *script, script_value *args,
		      size_t count, script_value *result)
{
	const char *path, *needle;
	uint64_t id;
	(void)script;
	(void)count;

	path = ipcbus_value_as_string(args[0].value, NULL);
	needle = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !*path || !needle || !*needle)
		return errno = EINVAL, -1;
	if (search_job)
		return errno = EBUSY, -1;
	if (!native_host || !native_host->submit_work)
		return errno = ENOTSUP, -1;
	search_job = calloc(1, sizeof(*search_job));
	if (!search_job)
		return -1;
	search_job->path = strdup(path);
	search_job->needle = strdup(needle);
	atomic_store(&search_cancel, false);
	if (!search_job->path || !search_job->needle ||
	    native_host->submit_work(native_host->ctx, search_work, search_job,
		"reg_search_done", &id) < 0) {
		search_free();
		return -1;
	}
	result->value = ipcbus_value_bool(true);
	return result->value ? 0 : -1;
}

static int reg_search_take(struct script *script, script_value *args,
			   size_t count, script_value *result)
{
	ipcbus_value *map, *matches;
	(void)script;
	(void)args;
	(void)count;

	if (!search_job)
		return errno = ENOENT, -1;
	/* Why the worker failed reaches the script with this call. */
	if (search_job->error) {
		int error = search_job->error;

		search_free();
		return errno = error, -1;
	}
	map = ipcbus_value_map();
	matches = ipcbus_value_array();
	if (!map || !matches)
		goto fail;
	for (size_t i = 0; i < search_job->count; i++) {
		const struct search_match *match = &search_job->matches[i];
		ipcbus_value *item = ipcbus_value_map();

		if (!item || map_set_string(item, "path", match->path) < 0 ||
		    map_set_bool(item, "value", match->name != NULL) < 0 ||
		    map_set_string(item, "name", match->name) < 0 ||
		    map_set_string(item, "type_name", match->type) < 0 ||
		    map_set_string(item, "summary", match->summary) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
		if (array_add(matches, item) < 0)
			goto fail;
	}
	if (map_set_bool(map, "truncated", search_job->truncated) < 0)
		goto fail;
	if (map_set(map, "matches", matches) < 0) {
		matches = NULL;
		goto fail;
	}
	search_free();
	result->value = map;
	return 0;
fail:
	ipcbus_value_free(matches);
	ipcbus_value_free(map);
	search_free();
	return -1;
}

static const script_api registry_apis[] = {
	{"reg.list", "ssi", 'v', reg_list_key},
	{"reg.value", "sssi", 'v', reg_value_get},
	{"reg.convert", "iiis", 'v', reg_convert},
	{"reg.apply", "ssv", 'v', reg_apply},
	{"reg.search", "ss", 'v', reg_search},
	{"reg.search_take", "", 'v', reg_search_take},
	{"reg.permissions", "s", 'v', reg_permissions},
};

const script_api *registry_editor_model_apis(size_t *count)
{
	if (count)
		*count = sizeof(registry_apis) / sizeof(*registry_apis);
	return registry_apis;
}

static void search_stop(void *opaque)
{
	(void)opaque;
	atomic_store(&search_cancel, true);
}

void registry_editor_model_bind(const struct aux_app_native_host *host)
{
	native_host = host;
	if (host->set_stop)
		host->set_stop(host->ctx, search_stop, NULL);
}

void registry_editor_model_fini(void)
{
	search_free();
	native_host = NULL;
}
