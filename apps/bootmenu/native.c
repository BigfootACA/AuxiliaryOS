/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.bootmenu. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>

#define BOOTMGR_BUS_PATH "/system/bootmgr"

static int bootm_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc;
	ipcbus_result reply = {.timeout_ms = 3000};
	ipcbus_value *val = NULL;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_read_property(bus, BOOTMGR_BUS_PATH, "entries", &reply);
	if (rc == 0 && reply.status >= 0)
		val = script_tree_import(reply.value);
	ipcbus_result_release(bus, &reply);
	if (!val) {
		memset(&reply, 0, sizeof(reply));
		reply.timeout_ms = 3000;
		rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, "ReadItems",
					NULL, &reply);
		if (rc == 0 && reply.status >= 0)
			val = script_tree_import(reply.value);
		ipcbus_result_release(bus, &reply);
	}
	ipcbus_destroy(bus);
	result->value = val ? val : ipcbus_value_array();
	return result->value ? 0 : -1;
}

static int bootm_rescan(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc;
	ipcbus_result reply = {.timeout_ms = 5000};

	(void)s;
	(void)args;
	(void)count;
	(void)result;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_call_method(bus, BOOTMGR_BUS_PATH, "Rescan", NULL, &reply);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static int bootm_boot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *id;
	int bus, rc;
	ipcbus_writer w;
	ipcbus_result reply = {.timeout_ms = 10000};

	(void)s;
	(void)count;
	(void)result;
	id = ipcbus_value_as_string(args[0].value, NULL);
	if (!id || !id[0]) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "id");
	ipcbus_write_string(&w, id);
	ipcbus_write_map_end(&w);
	rc = ipcbus_call_method_writer(bus, BOOTMGR_BUS_PATH, "Boot",
				       &w, &reply);
	ipcbus_writer_fini(&w);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static const script_api bootm_apis[] = {
	{"bootm.list", "", 'v', bootm_list},
	{"bootm.rescan", "", '-', bootm_rescan},
	{"bootm.boot", "s", '-', bootm_boot},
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
	return host->register_apis(host->ctx, bootm_apis,
				   sizeof(bootm_apis) / sizeof(*bootm_apis),
				   NULL);
}
