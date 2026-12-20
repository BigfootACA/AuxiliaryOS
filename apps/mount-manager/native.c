/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.mount-manager. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

static int mnt_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	FILE *f;
	char line[512];
	ipcbus_value *arr;

	(void)s;
	(void)args;
	(void)count;
	arr = ipcbus_value_array();
	if (!arr) {
		errno = ENOMEM;
		return -1;
	}
	f = fopen("/proc/mounts", "r");
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			char src[128], tgt[128], fs[64], opts[128];
			ipcbus_value *item;

			if (sscanf(line, "%127s %127s %63s %127s",
				   src, tgt, fs, opts) < 3)
				continue;
			item = ipcbus_value_map();
			if (!item)
				continue;
			(void)ipcbus_value_set(item, "source",
					       ipcbus_value_string(src));
			(void)ipcbus_value_set(item, "target",
					       ipcbus_value_string(tgt));
			(void)ipcbus_value_set(item, "fstype",
					       ipcbus_value_string(fs));
			if (ipcbus_value_append(arr, item) < 0)
				ipcbus_value_free(item);
		}
		fclose(f);
	}
	result->value = arr;
	return 0;
}

static int mnt_mount(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *src, *tgt, *fs;

	(void)s;
	(void)count;
	(void)result;
	src = ipcbus_value_as_string(args[0].value, NULL);
	tgt = ipcbus_value_as_string(args[1].value, NULL);
	fs = ipcbus_value_as_string(args[2].value, NULL);
	if (!src || !tgt || !tgt[0] || !fs || !fs[0]) {
		errno = EINVAL;
		return -1;
	}
	(void)mkdir(tgt, 0755);
	return mount(src, tgt, fs, 0, NULL);
}

static int mnt_umount(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *tgt;

	(void)s;
	(void)count;
	(void)result;
	tgt = ipcbus_value_as_string(args[0].value, NULL);
	if (!tgt || !tgt[0]) {
		errno = EINVAL;
		return -1;
	}
	return umount(tgt);
}

static const script_api mnt_apis[] = {
	{"mnt.list", "", 'v', mnt_list},
	{"mnt.mount", "sss", '-', mnt_mount},
	{"mnt.umount", "s", '-', mnt_umount},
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
	return host->register_apis(host->ctx, mnt_apis,
				   sizeof(mnt_apis) / sizeof(*mnt_apis), NULL);
}
