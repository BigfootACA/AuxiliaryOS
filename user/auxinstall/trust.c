// SPDX-License-Identifier: LGPL-3.0-or-later
#include "service.h"

#include <auxinstall/crypto-params.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUXINSTALL_TRUST_PATH_MAX 256U

static int read_all_fd(int fd, void *data, size_t size)
{
	uint8_t *bytes = data;

	while (size) {
		ssize_t count = read(fd, bytes, size);

		if (count < 0) {
			if (errno == EINTR)
				continue;
			return AUX_INSTALL_E_KEY;
		}
		if (!count)
			return AUX_INSTALL_E_KEY;
		bytes += count;
		size -= (size_t)count;
	}
	return AUX_INSTALL_OK;
}

static int read_key(const char *path, const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	struct aux_install_sha256 sha;
	struct stat info;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];
	uint8_t extra;
	int fd, error;

	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return AUX_INSTALL_E_KEY;
	error = fstat(fd, &info);
	if (error || !S_ISREG(info.st_mode) || (info.st_mode & 0022) || info.st_uid ||
		info.st_size != AUX_INSTALL_PUBLIC_KEY_SIZE)
		error = AUX_INSTALL_E_KEY;
	if (!error)
		error = read_all_fd(fd, public_key, AUX_INSTALL_PUBLIC_KEY_SIZE);
	if (!error && read(fd, &extra, 1) != 0)
		error = AUX_INSTALL_E_KEY;
	close(fd);
	if (error)
		return error;
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, public_key, AUX_INSTALL_PUBLIC_KEY_SIZE);
	aux_install_sha256_final(&sha, digest);
	return memcmp(digest, id, AUX_INSTALL_KEY_ID_SIZE) ? AUX_INSTALL_E_KEY :
		AUX_INSTALL_OK;
}

int auxinstall_manifest_key_lookup(void *context,
	const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	static const char digits[] = "0123456789abcdef";
	const char *directory = context ? context : AUXINSTALL_TRUST_DIR;
	char key_id[AUX_INSTALL_KEY_ID_SIZE * 2 + 1];
	char path[AUXINSTALL_TRUST_PATH_MAX];
	int length;

	if (!id || !public_key || !directory || !*directory)
		return AUX_INSTALL_E_ARGUMENT;
	for (size_t index = 0; index < AUX_INSTALL_KEY_ID_SIZE; index++) {
		key_id[index * 2] = digits[id[index] >> 4];
		key_id[index * 2 + 1] = digits[id[index] & 15];
	}
	key_id[sizeof(key_id) - 1] = 0;
	length = snprintf(path, sizeof(path), "%s/%s", directory, key_id);
	if (length < 0 || (size_t)length >= sizeof(path))
		return AUX_INSTALL_E_KEY;
	return read_key(path, id, public_key);
}
