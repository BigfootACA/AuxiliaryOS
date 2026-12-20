/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.confmgr. */

#include <conf.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cfg_state {
	int bus;
};

static int cfg_bus(struct script *s)
{
	struct cfg_state *st = script_call_data(s);

	if (!st)
		return -1;
	if (st->bus < 0)
		st->bus = ipcbus_create();
	return st->bus;
}

static void format_preview(const ipcbus_value *v, char *out, size_t cap)
{
	int64_t iv = 0;
	bool bv = false;
	const char *sv;

	if (!v) {
		snprintf(out, cap, "null");
		return;
	}
	switch (ipcbus_value_type(v)) {
	case IPCBUS_TYPE_STRING:
		sv = ipcbus_value_as_string(v, NULL);
		snprintf(out, cap, "%s", sv ? sv : "");
		break;
	case IPCBUS_TYPE_INTEGER:
		(void)ipcbus_value_as_int(v, &iv);
		snprintf(out, cap, "%lld", (long long)iv);
		break;
	case IPCBUS_TYPE_BOOL:
		(void)ipcbus_value_as_bool(v, &bv);
		snprintf(out, cap, "%s", bv ? "true" : "false");
		break;
	case IPCBUS_TYPE_ARRAY:
		snprintf(out, cap, "[%zu items]", ipcbus_value_count(v));
		break;
	case IPCBUS_TYPE_MAP:
		snprintf(out, cap, "{%zu keys}", ipcbus_value_count(v));
		break;
	default:
		snprintf(out, cap, "<value>");
		break;
	}
}

static int cfg_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *ns, *path;
	int bus;
	ipcbus_value *names = NULL, *arr = NULL;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !path) {
		errno = EINVAL;
		return -1;
	}
	bus = cfg_bus(s);
	if (bus < 0)
		return -1;
	if (conf_list(bus, ns, path, &names) < 0)
		return -1;
	arr = ipcbus_value_array();
	if (!arr) {
		ipcbus_value_free(names);
		errno = ENOMEM;
		return -1;
	}
	if (names && ipcbus_value_type(names) == IPCBUS_TYPE_MAP) {
		size_t n = ipcbus_value_count(names);

		for (size_t i = 0; i < n; i++) {
			const char *name = ipcbus_value_key_at(names, i);
			const ipcbus_value *listed = name ?
				ipcbus_value_get(names, name) : NULL;
			char full[256], preview[80];
			ipcbus_value *val = NULL, *item;
			bool branch = false;

			if (!name || !name[0])
				continue;
			(void)ipcbus_value_as_bool(listed, &branch);
			if (!strcmp(path, "/"))
				snprintf(full, sizeof(full), "/%s", name);
			else
				snprintf(full, sizeof(full), "%s/%s",
					 path, name);
			item = ipcbus_value_map();
			if (!item)
				continue;
			(void)ipcbus_value_set(item, "name",
					       ipcbus_value_string(name));
			(void)ipcbus_value_set(item, "branch",
					       ipcbus_value_bool(branch));
			if (!branch && conf_get(bus, ns, full, &val) == 0 &&
			    val) {
				format_preview(val, preview, sizeof(preview));
				(void)ipcbus_value_set(
					item, "preview",
					ipcbus_value_string(preview));
				ipcbus_value_free(val);
			}
			if (ipcbus_value_append(arr, item) < 0)
				ipcbus_value_free(item);
		}
	}
	ipcbus_value_free(names);
	result->value = arr;
	return 0;
}

static int cfg_get(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *ns, *path;
	int bus, rc;
	ipcbus_value *val = NULL;

	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = cfg_bus(s);
	if (bus < 0)
		return -1;
	rc = conf_get(bus, ns, path, &val);
	if (rc < 0 || !val) {
		ipcbus_value_free(val);
		return -1;
	}
	result->value = val;
	return 0;
}

static int cfg_set(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *ns, *path;
	int bus;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = cfg_bus(s);
	if (bus < 0)
		return -1;
	return conf_set(bus, ns, path, args[2].value);
}

static int cfg_delete(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *ns, *path;
	int bus;

	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = cfg_bus(s);
	if (bus < 0)
		return -1;
	return conf_delete(bus, ns, path);
}

static const script_api cfg_apis[] = {
	{"cfg.list", "ss", 'v', cfg_list},
	{"cfg.get", "ss", 'v', cfg_get},
	{"cfg.set", "ssv", '-', cfg_set},
	{"cfg.delete", "ss", '-', cfg_delete},
};

static void cfg_fini(void *opaque)
{
	struct cfg_state *st = opaque;

	if (!st)
		return;
	if (st->bus >= 0)
		ipcbus_destroy(st->bus);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct cfg_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	st = calloc(1, sizeof(*st));
	if (!st) {
		errno = ENOMEM;
		return -1;
	}
	st->bus = -1;
	if (host->register_apis(host->ctx, cfg_apis,
				sizeof(cfg_apis) / sizeof(*cfg_apis),
				st) < 0) {
		free(st);
		return -1;
	}
	if (fini_out)
		*fini_out = cfg_fini;
	if (opaque_out)
		*opaque_out = st;
	return 0;
}
