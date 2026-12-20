/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.registry-editor. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <regedit.h>
#include <script/script.h>
#include <stdlib.h>

static int reg_list_key(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path, *key;
	regedit_hive hive = {0};
	hive_node_h node;
	hive_node_h *children;
	hive_value_h *vals;
	ipcbus_value *map, *keys_arr, *vals_arr;

	(void)s;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	key = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !path[0] || !key) {
		errno = EINVAL;
		return -1;
	}
	if (regedit_open(&hive, path, true) < 0)
		return -1;
	node = regedit_node(&hive, key, false);
	if (!node) {
		regedit_close(&hive);
		errno = ENOENT;
		return -1;
	}
	map = ipcbus_value_map();
	keys_arr = ipcbus_value_array();
	vals_arr = ipcbus_value_array();
	if (!map || !keys_arr || !vals_arr) {
		ipcbus_value_free(map);
		ipcbus_value_free(keys_arr);
		ipcbus_value_free(vals_arr);
		regedit_close(&hive);
		errno = ENOMEM;
		return -1;
	}
	children = hivex_node_children(hive.hive, node);
	for (size_t i = 0; children && children[i]; i++) {
		char *name = hivex_node_name(hive.hive, children[i]);

		if (name) {
			ipcbus_value *el = ipcbus_value_string(name);

			if (!el || ipcbus_value_append(keys_arr, el) < 0)
				ipcbus_value_free(el);
			free(name);
		}
	}
	free(children);
	vals = hivex_node_values(hive.hive, node);
	for (size_t i = 0; vals && vals[i]; i++) {
		char *name = hivex_value_key(hive.hive, vals[i]);
		hive_type type = hive_t_REG_NONE;
		size_t vlen = 0;
		ipcbus_value *item = ipcbus_value_map();

		(void)hivex_value_type(hive.hive, vals[i], &type, &vlen);
		if (item) {
			(void)ipcbus_value_set(item, "name",
					       ipcbus_value_string(name ? name : ""));
			(void)ipcbus_value_set(item, "type",
					       ipcbus_value_string(
						       regedit_type_name(type)));
			if (ipcbus_value_append(vals_arr, item) < 0)
				ipcbus_value_free(item);
		}
		free(name);
	}
	free(vals);
	regedit_close(&hive);
	(void)ipcbus_value_set(map, "subkeys", keys_arr);
	(void)ipcbus_value_set(map, "values", vals_arr);
	result->value = map;
	return 0;
}

static const script_api reg_apis[] = {
	{"reg.list", "ss", 'v', reg_list_key},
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
	return host->register_apis(host->ctx, reg_apis,
				   sizeof(reg_apis) / sizeof(*reg_apis), NULL);
}
