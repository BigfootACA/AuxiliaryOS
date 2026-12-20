/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.abootimg. */

#include <abootimg-image.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int aboot_inspect(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;
	abootimg_image img;
	char err[256] = {0}, summary[1024] = {0};

	(void)s;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	memset(&img, 0, sizeof(img));
	if (abootimg_image_load_file(path, &img, err, sizeof(err)) < 0) {
		errno = EINVAL;
		return -1;
	}
	abootimg_summary(&img, summary, sizeof(summary));
	abootimg_image_free(&img);
	result->value = ipcbus_value_string(summary);
	return result->value ? 0 : -1;
}

static int aboot_unpack(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path, *dir;
	abootimg_image img;
	char err[256] = {0};
	char kpath[256], rpath[256], spath[256], dtbo[256], dtb[256];
	int rc;

	(void)s;
	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	dir = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !path[0] || !dir || !dir[0]) {
		errno = EINVAL;
		return -1;
	}
	(void)mkdir(dir, 0755);
	memset(&img, 0, sizeof(img));
	if (abootimg_image_load_file(path, &img, err, sizeof(err)) < 0)
		return -1;
	snprintf(kpath, sizeof(kpath), "%s/kernel", dir);
	snprintf(rpath, sizeof(rpath), "%s/ramdisk", dir);
	snprintf(spath, sizeof(spath), "%s/second", dir);
	snprintf(dtbo, sizeof(dtbo), "%s/recovery_dtbo", dir);
	snprintf(dtb, sizeof(dtb), "%s/dtb", dir);
	rc = abootimg_image_extract(&img, kpath, rpath, spath, dtbo, dtb,
				    err, sizeof(err));
	abootimg_image_free(&img);
	return rc;
}

static const script_api aboot_apis[] = {
	{"aboot.inspect", "s", 'v', aboot_inspect},
	{"aboot.unpack", "ss", '-', aboot_unpack},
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
	return host->register_apis(host->ctx, aboot_apis,
				   sizeof(aboot_apis) / sizeof(*aboot_apis),
				   NULL);
}
