/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <install/signing.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int trust_lookup(void *context, const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	const char *root = context ? context : INSTALL_TRUST_ROOT;
	char path[sizeof(INSTALL_TRUST_ROOT) + 1 + AUX_INSTALL_KEY_ID_SIZE * 2];
	char hex[AUX_INSTALL_KEY_ID_SIZE * 2 + 1];
	struct stat info;
	ssize_t got;
	int fd;

	for (size_t i = 0; i < AUX_INSTALL_KEY_ID_SIZE; i++)
		snprintf(hex + i * 2, 3, "%02x", id[i]);
	if (snprintf(path, sizeof(path), "%s/%s", root, hex) >= (int)sizeof(path))
		return AUX_INSTALL_E_KEY;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return errno == ENOENT ? AUX_INSTALL_E_KEY : AUX_INSTALL_E_IO;
	if (fstat(fd, &info) < 0) {
		close(fd);
		return AUX_INSTALL_E_IO;
	}
	if (!S_ISREG(info.st_mode) || info.st_uid || (info.st_mode & 0222) ||
	    info.st_size != (off_t)AUX_INSTALL_PUBLIC_KEY_SIZE) {
		close(fd);
		return AUX_INSTALL_E_KEY;
	}
	got = read(fd, public_key, AUX_INSTALL_PUBLIC_KEY_SIZE);
	close(fd);
	if (got < 0)
		return AUX_INSTALL_E_IO;
	return got == (ssize_t)AUX_INSTALL_PUBLIC_KEY_SIZE ? AUX_INSTALL_OK : AUX_INSTALL_E_KEY;
}

int install_manifest_verify(const void *envelope, size_t size, uint64_t floor,
	aux_install_key_lookup lookup, void *context,
	struct aux_install_manifest *result)
{
	return aux_install_manifest_verify(envelope, size, floor, lookup, context, result);
}

int install_manifest_verify_trustd(const void *envelope, size_t size, uint64_t floor,
	struct aux_install_manifest *result)
{
	return aux_install_manifest_verify(envelope, size, floor, trust_lookup, NULL, result);
}
