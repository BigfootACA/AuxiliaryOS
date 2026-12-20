/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.acpi. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>

#define ACPI_BUS_PATH "/kernel/firmware/acpi"

static int acpi_snapshot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int bus, rc;
	ipcbus_result reply = {.timeout_ms = 3000};
	ipcbus_value *val;

	(void)s;
	(void)args;
	(void)count;
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	rc = ipcbus_call_method(bus, ACPI_BUS_PATH, "Snapshot", NULL, &reply);
	if (rc < 0 || reply.status < 0) {
		int err = rc < 0 ? errno : -reply.status;

		ipcbus_result_release(bus, &reply);
		ipcbus_destroy(bus);
		errno = err ? err : ENODEV;
		return -1;
	}
	val = script_tree_import(reply.value);
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	if (!val) {
		errno = ENOMEM;
		return -1;
	}
	result->value = val;
	return 0;
}

static const script_api acpi_apis[] = {
	{"acpi.snapshot", "", 'v', acpi_snapshot},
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
	return host->register_apis(host->ctx, acpi_apis,
				   sizeof(acpi_apis) / sizeof(*acpi_apis),
				   NULL);
}
