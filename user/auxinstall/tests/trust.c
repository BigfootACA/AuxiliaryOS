// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../service.h"

#include <auxinstall/crypto-params.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "auxinstall-vectors.h"

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall trust: %s\n", name);
	}
}

static int write_all(int fd, const void *data, size_t size)
{
	const uint8_t *bytes = data;

	while (size) {
		ssize_t count = write(fd, bytes, size);

		if (count < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (!count)
			return -1;
		bytes += count;
		size -= (size_t)count;
	}
	return 0;
}

int main(void)
{
	static const uint8_t manifest_key_id[AUX_INSTALL_KEY_ID_SIZE] = {
		0xa1, 0x81, 0x12, 0xb0, 0xb7, 0xb4, 0x22, 0x5f,
	};
	struct aux_install_sha256 sha;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE];
	char directory[64];
	char path[64 + 17] = {0};
	bool directory_created;
	int fd, length;

	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, v_manifest_public,
		AUX_INSTALL_PUBLIC_KEY_SIZE);
	aux_install_sha256_final(&sha, digest);
	check(!memcmp(digest, manifest_key_id, sizeof(manifest_key_id)),
		"manifest vector key ID matches SHA-256");
	length = snprintf(directory, sizeof(directory), "/tmp/auxinstall-trust-%ld",
		(long)getpid());
	directory_created = length > 0 && (size_t)length < sizeof(directory) &&
		!mkdir(directory, 0700);
	check(directory_created, "create trust directory");
	if (!failures) {
		snprintf(path, sizeof(path), "%s/a18112b0b7b4225f", directory);
		fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0400);
		check(fd >= 0, "create raw manifest trust key");
		if (fd >= 0) {
			check(!write_all(fd, v_manifest_public,
				AUX_INSTALL_PUBLIC_KEY_SIZE), "write raw manifest trust key");
			close(fd);
		}
	}
	if (!failures) {
		check(!auxinstall_manifest_key_lookup(directory, manifest_key_id,
			public_key) && !memcmp(public_key, v_manifest_public,
			AUX_INSTALL_PUBLIC_KEY_SIZE), "load manifest trust key");
		check(auxinstall_manifest_key_lookup(directory, (const uint8_t[]){
			0xa1, 0x81, 0x12, 0xb0, 0xb7, 0xb4, 0x22, 0x50,
		}, public_key) == AUX_INSTALL_E_KEY,
			"reject mismatched trust key ID");
		check(!chmod(path, 0666) && auxinstall_manifest_key_lookup(directory,
			manifest_key_id, public_key) == AUX_INSTALL_E_KEY,
			"reject a world-writable trust key");
		if (getuid() == 0)
			check(!chmod(path, 0400) && !chown(path, 1000, 1000) &&
				auxinstall_manifest_key_lookup(directory, manifest_key_id,
				public_key) == AUX_INSTALL_E_KEY,
				"reject a trust key owned by a non-root user");
	}
	if (path[0])
		unlink(path);
	if (directory_created)
		rmdir(directory);
	printf("auxinstall trust: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
