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

	(void)s;
	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!ns || !path) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	if (conf_list(bus, ns, path, &names) < 0) {
		int err = errno;

		ipcbus_destroy(bus);
		errno = err;
		return -1;
	}
	arr = ipcbus_value_array();
	if (!arr) {
		ipcbus_value_free(names);
		ipcbus_destroy(bus);
		errno = ENOMEM;
		return -1;
	}
	if (names && ipcbus_value_type(names) == IPCBUS_TYPE_ARRAY) {
		size_t n = ipcbus_value_count(names);

		for (size_t i = 0; i < n; i++) {
			const ipcbus_value *el = ipcbus_value_at(names, i);
			const char *name = ipcbus_value_as_string(el, NULL);
			char full[256], preview[80];
			ipcbus_value *sub = NULL, *val = NULL, *item;
			bool branch = false;

			if (!name || !name[0])
				continue;
			if (!strcmp(path, "/"))
				snprintf(full, sizeof(full), "/%s", name);
			else
				snprintf(full, sizeof(full), "%s/%s",
					 path, name);
			if (conf_list(bus, ns, full, &sub) == 0 && sub &&
			    ipcbus_value_count(sub) > 0)
				branch = true;
			ipcbus_value_free(sub);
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
	ipcbus_destroy(bus);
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

	(void)s;
	(void)count;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = conf_get(bus, ns, path, &val);
	ipcbus_destroy(bus);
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
	int bus, rc;

	(void)s;
	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = conf_set(bus, ns, path, args[2].value);
	ipcbus_destroy(bus);
	return rc;
}

static int cfg_delete(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *ns, *path;
	int bus, rc;

	(void)s;
	(void)count;
	(void)result;
	ns = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = conf_delete(bus, ns, path);
	ipcbus_destroy(bus);
	return rc;
}

static const script_api cfg_apis[] = {
	{"cfg.list", "ss", 'v', cfg_list},
	{"cfg.get", "ss", 'v', cfg_get},
	{"cfg.set", "ssv", '-', cfg_set},
	{"cfg.delete", "ss", '-', cfg_delete},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	(void)fini_out;
	(void)opaque_out;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
	    !host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	return host->register_apis(host->ctx, cfg_apis,
				   sizeof(cfg_apis) / sizeof(*cfg_apis), NULL);
}
