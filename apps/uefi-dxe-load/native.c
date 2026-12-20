/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.uefi-dxe-load. */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syscall.h>
#include <unistd.h>

struct dxe_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

static int dxe_scan(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	ipcbus_value *arr;
	int dirfd;
	char *buf;
	ssize_t len;

	(void)s;
	(void)args;
	(void)count;
	arr = ipcbus_value_array();
	if (!arr) {
		errno = ENOMEM;
		return -1;
	}
	dirfd = open("/efi", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd >= 0) {
		buf = malloc(4096);
		if (buf) {
			while ((len = getdents64(dirfd, buf, 4096)) > 0) {
				for (size_t at = 0; at < (size_t)len;) {
					struct dxe_dirent64 *de =
						(struct dxe_dirent64 *)(buf + at);
					char full[256];
					size_t nlen;

					if (!de->d_reclen ||
					    at + de->d_reclen > (size_t)len)
						break;
					at += de->d_reclen;
					nlen = strlen(de->d_name);
					if (nlen < 5U ||
					    strcmp(de->d_name + nlen - 4U, ".efi"))
						continue;
					snprintf(full, sizeof(full),
						 "/efi/%s", de->d_name);
					{
						ipcbus_value *el =
							ipcbus_value_string(full);

						if (!el ||
						    ipcbus_value_append(arr, el) < 0)
							ipcbus_value_free(el);
					}
				}
			}
			free(buf);
		}
		close(dirfd);
	}
	result->value = arr;
	return 0;
}

static int dxe_load(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;
	int bus, rc;
	ipcbus_writer w;
	ipcbus_result reply = {.timeout_ms = 10000};

	(void)s;
	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || strncmp(path, "/efi/", 5) || !path[5]) {
		errno = EACCES;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	ipcbus_writer_init(&w, NULL, 0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w, "path");
	ipcbus_write_string(&w, path);
	ipcbus_write_map_end(&w);
	rc = ipcbus_call_method_writer(bus, "/kernel/firmware/efi",
				       "LoadImage", &w, &reply);
	ipcbus_writer_fini(&w);
	if (rc == 0 && reply.status < 0) {
		errno = -reply.status;
		rc = -1;
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_destroy(bus);
	return rc;
}

static const script_api dxe_apis[] = {
	{"dxe.scan", "", 'v', dxe_scan},
	{"dxe.load", "s", '-', dxe_load},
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
	return host->register_apis(host->ctx, dxe_apis,
				   sizeof(dxe_apis) / sizeof(*dxe_apis), NULL);
}
