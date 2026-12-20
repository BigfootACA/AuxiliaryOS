/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.boot-linux. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>

#define BOOTMGR_BUS_PATH "/system/bootmgr"

static int bootlnx_boot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *kernel, *initrd, *dtb, *cmdline;
	int bus, rc;
	ipcbus_writer w;
	ipcbus_result reply = {.timeout_ms = 10000};

	(void)s;
	(void)count;
	(void)result;
	kernel = ipcbus_value_as_string(args[0].value, NULL);
	initrd = ipcbus_value_as_string(args[1].value, NULL);
	dtb = ipcbus_value_as_string(args[2].value, NULL);
	cmdline = ipcbus_value_as_string(args[3].value, NULL);
	if (!kernel || !kernel[0]) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "kernel");
	ipcbus_write_string(&w, kernel);
	if (initrd && initrd[0]) {
		ipcbus_write_key(&w, "initrd");
		ipcbus_write_string(&w, initrd);
	}
	if (dtb && dtb[0]) {
		ipcbus_write_key(&w, "dtb");
		ipcbus_write_string(&w, dtb);
	}
	if (cmdline && cmdline[0]) {
		ipcbus_write_key(&w, "cmdline");
		ipcbus_write_string(&w, cmdline);
	}
	ipcbus_write_map_end(&w);
	rc = ipcbus_call_method_writer(bus, BOOTMGR_BUS_PATH, "BootLinux",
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

static const script_api bootlnx_apis[] = {
	{"bootlnx.boot", "ssss", '-', bootlnx_boot},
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
	return host->register_apis(host->ctx, bootlnx_apis,
				   sizeof(bootlnx_apis) /
				   sizeof(*bootlnx_apis), NULL);
}
