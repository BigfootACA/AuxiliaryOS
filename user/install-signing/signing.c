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
	char hex[AUX_INSTALL_KEY_ID_SIZE * 2 + 1];
	struct stat root_info;
	struct stat info;
	int root_fd = -1, fd = -1;
	size_t offset = 0;
	int error = AUX_INSTALL_E_IO;

	for (size_t i = 0; i < AUX_INSTALL_KEY_ID_SIZE; i++)
		snprintf(hex + i * 2, 3, "%02x", id[i]);
	root_fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (root_fd < 0)
		return errno == ENOENT || errno == ELOOP || errno == ENOTDIR || errno == EACCES ?
			AUX_INSTALL_E_KEY : AUX_INSTALL_E_IO;
	if (fstat(root_fd, &root_info) < 0)
		goto done;
	if (!S_ISDIR(root_info.st_mode) || root_info.st_uid || (root_info.st_mode & 0222)) {
		error = AUX_INSTALL_E_KEY;
		goto done;
	}
	fd = openat(root_fd, hex, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		error = errno == ENOENT || errno == ELOOP || errno == ENOTDIR || errno == EACCES ?
			AUX_INSTALL_E_KEY : AUX_INSTALL_E_IO;
		goto done;
	}
	if (fstat(fd, &info) < 0)
		goto done;
	if (!S_ISREG(info.st_mode) || info.st_uid || (info.st_mode & 0222) ||
	    info.st_size != (off_t)AUX_INSTALL_PUBLIC_KEY_SIZE) {
		error = AUX_INSTALL_E_KEY;
		goto done;
	}
	while (offset < AUX_INSTALL_PUBLIC_KEY_SIZE) {
		ssize_t got = read(fd, public_key + offset, AUX_INSTALL_PUBLIC_KEY_SIZE - offset);

		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			goto done;
		if (!got) {
			error = AUX_INSTALL_E_KEY;
			goto done;
		}
		offset += (size_t)got;
	}
	error = AUX_INSTALL_OK;
done:
	if (fd >= 0)
		close(fd);
	if (root_fd >= 0)
		close(root_fd);
	return error;
}

int install_manifest_verify(const void *envelope, size_t size, uint64_t floor,
	aux_install_key_lookup lookup, void *context,
	struct aux_install_manifest *result)
{
	return aux_install_manifest_verify(envelope, size, floor, lookup, context, result);
}

int install_manifest_verify_trustd(const void *envelope, size_t size, uint64_t floor,
	const char *trust_root, struct aux_install_manifest *result)
{
	return aux_install_manifest_verify(envelope, size, floor, trust_lookup,
		(void *)(trust_root ? trust_root : INSTALL_TRUST_ROOT), result);
}
