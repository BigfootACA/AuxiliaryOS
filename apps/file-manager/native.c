/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.file-manager. */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <limits.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syscall.h>
#include <unistd.h>

struct fm_dirent64 {
	uint64_t d_ino;
	int64_t d_off;
	uint16_t d_reclen;
	uint8_t d_type;
	char d_name[];
};

static int fm_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *dir;
	int dirfd;
	char *buf;
	ssize_t len;
	ipcbus_value *arr;

	(void)s;
	(void)count;
	dir = ipcbus_value_as_string(args[0].value, NULL);
	if (!dir || !dir[0]) {
		errno = EINVAL;
		return -1;
	}
	dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd < 0)
		return -1;
	buf = malloc(4096);
	arr = ipcbus_value_array();
	if (!buf || !arr) {
		free(buf);
		ipcbus_value_free(arr);
		close(dirfd);
		errno = ENOMEM;
		return -1;
	}
	while ((len = getdents64(dirfd, buf, 4096)) > 0) {
		for (size_t at = 0; at < (size_t)len;) {
			struct fm_dirent64 *de = (struct fm_dirent64 *)(buf + at);
			struct stat st;
			ipcbus_value *item;

			if (!de->d_reclen || at + de->d_reclen > (size_t)len)
				break;
			at += de->d_reclen;
			if (!strcmp(de->d_name, ".") ||
			    !strcmp(de->d_name, ".."))
				continue;
			memset(&st, 0, sizeof(st));
			(void)fstatat(dirfd, de->d_name, &st,
				      AT_SYMLINK_NOFOLLOW);
			item = ipcbus_value_map();
			if (!item)
				continue;
			(void)ipcbus_value_set(item, "name",
					       ipcbus_value_string(de->d_name));
			(void)ipcbus_value_set(item, "dir",
					       ipcbus_value_bool(
						       S_ISDIR(st.st_mode)));
			(void)ipcbus_value_set(item, "size",
					       ipcbus_value_int(
						       (int64_t)st.st_size));
			if (ipcbus_value_append(arr, item) < 0)
				ipcbus_value_free(item);
		}
	}
	free(buf);
	close(dirfd);
	result->value = arr;
	return 0;
}

static int fm_mkdir(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;

	(void)s;
	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	return mkdir(path, 0755);
}

static int fm_remove(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;
	struct stat st;

	(void)s;
	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	if (lstat(path, &st) < 0)
		return -1;
	return S_ISDIR(st.st_mode) ? rmdir(path) : unlink(path);
}

static int fm_open_with(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *pkg, *path;
	int fd, bus, rc;
	ipcbus_writer w;
	ipcbus_result reply = {.timeout_ms = 3000};

	(void)s;
	(void)count;
	(void)result;
	pkg = ipcbus_value_as_string(args[0].value, NULL);
	path = ipcbus_value_as_string(args[1].value, NULL);
	if (!pkg || !pkg[0] || !path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	fd = open("/tmp/.aux-open-path",
		  O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		(void)write(fd, path, strlen(path));
		close(fd);
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	ipcbus_writer_init(&w, NULL, 0);
	rc = ipcbus_write_map_begin(&w);
	if (!rc)
		rc = ipcbus_write_key(&w, "id");
	if (!rc)
		rc = ipcbus_write_string(&w, pkg);
	if (!rc)
		rc = ipcbus_write_map_end(&w);
	if (!rc)
		rc = ipcbus_call_method_writer(bus, "/system/pkgd", "Launch",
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

static const script_api fm_apis[] = {
	{"fm.list", "s", 'v', fm_list},
	{"fm.mkdir", "s", '-', fm_mkdir},
	{"fm.remove", "s", '-', fm_remove},
	{"fm.open_with", "ss", '-', fm_open_with},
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
	return host->register_apis(host->ctx, fm_apis,
				   sizeof(fm_apis) / sizeof(*fm_apis), NULL);
}
