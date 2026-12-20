/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.text-editor. */

#include <errno.h>
#include <fcntl.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TXTED_MAX_BYTES (1024U * 1024U)

static int txted_read(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path;
	int fd;
	struct stat st;
	char *buf;
	size_t used = 0;

	(void)s;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	if (!path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		errno = EINVAL;
		return -1;
	}
	if ((uint64_t)st.st_size > TXTED_MAX_BYTES) {
		close(fd);
		errno = EFBIG;
		return -1;
	}
	buf = malloc((size_t)st.st_size + 1U);
	if (!buf) {
		close(fd);
		errno = ENOMEM;
		return -1;
	}
	while (used < (size_t)st.st_size) {
		ssize_t n = read(fd, buf + used, (size_t)st.st_size - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		used += (size_t)n;
	}
	close(fd);
	buf[used] = '\0';
	result->value = ipcbus_value_stringn(buf, used);
	free(buf);
	return result->value ? 0 : -1;
}

static int txted_write(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path, *data;
	size_t len = 0, used = 0;
	int fd;

	(void)s;
	(void)count;
	(void)result;
	path = ipcbus_value_as_string(args[0].value, NULL);
	data = ipcbus_value_as_string(args[1].value, &len);
	if (!path || !path[0] || !data) {
		errno = EINVAL;
		return -1;
	}
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	while (used < len) {
		ssize_t n = write(fd, data + used, len - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			errno = EIO;
			return -1;
		}
		used += (size_t)n;
	}
	if (close(fd) < 0)
		return -1;
	return 0;
}

static const script_api txted_apis[] = {
	{"txted.read", "s", 'v', txted_read},
	{"txted.write", "ss", '-', txted_write},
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
	return host->register_apis(host->ctx, txted_apis,
				   sizeof(txted_apis) / sizeof(*txted_apis),
				   NULL);
}
