/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.boot-config. */

#include <bcdedit.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>

static int bcd_list_objects(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;
	bcd_store *store;
	bcd_object **objs;
	ipcbus_value *arr;

	(void)s;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	store = bcd_store_open(path, false);
	if (!store)
		return -1;
	arr = ipcbus_value_array();
	if (!arr) {
		bcd_store_close(store);
		errno = ENOMEM;
		return -1;
	}
	objs = bcd_store_objects(store);
	for (size_t i = 0; objs && objs[i]; i++) {
		ipcbus_value *item = ipcbus_value_map();
		const char *key = bcd_object_key(objs[i]);
		const char *tname = bcd_object_type_name(objs[i]);
		char *desc = bcd_object_description(objs[i]);

		if (!item) {
			free(desc);
			continue;
		}
		(void)ipcbus_value_set(item, "key",
				       ipcbus_value_string(key ? key : ""));
		(void)ipcbus_value_set(item, "type",
				       ipcbus_value_string(tname ? tname : ""));
		(void)ipcbus_value_set(item, "description",
				       ipcbus_value_string(desc ? desc : ""));
		free(desc);
		if (ipcbus_value_append(arr, item) < 0)
			ipcbus_value_free(item);
	}
	free(objs);
	bcd_store_close(store);
	result->value = arr;
	return 0;
}

static const script_api bcd_apis[] = {
	{"bcd.list", "s", 'v', bcd_list_objects},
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
	return host->register_apis(host->ctx, bcd_apis,
				   sizeof(bcd_apis) / sizeof(*bcd_apis), NULL);
}
