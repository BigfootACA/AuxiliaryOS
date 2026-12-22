/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "auxfs.h"

#include <auxinstall/meta.h>

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#define AUXFS_TRUST_DIR "/etc/trust.d"

struct auxfs_trust_store {
	const char *directory;
};

static int read_key(const char *path, const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	struct aux_install_sha256 sha;
	struct stat info;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];
	uint8_t extra;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	ssize_t received;

	if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) ||
		(info.st_mode & 0022) || info.st_uid != 0 ||
		info.st_size != AUX_INSTALL_PUBLIC_KEY_SIZE) {
		if (fd >= 0)
			close(fd);
		return AUX_INSTALL_E_KEY;
	}
	received = read(fd, key, AUX_INSTALL_PUBLIC_KEY_SIZE);
	if (received != AUX_INSTALL_PUBLIC_KEY_SIZE ||
		read(fd, &extra, 1) != 0) {
		close(fd);
		return AUX_INSTALL_E_KEY;
	}
	close(fd);
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, key, AUX_INSTALL_PUBLIC_KEY_SIZE);
	aux_install_sha256_final(&sha, digest);
	return memcmp(digest, id, AUX_INSTALL_KEY_ID_SIZE) ? AUX_INSTALL_E_KEY :
		AUX_INSTALL_OK;
}

static int read_secret_fd(int fd, uint8_t key[AUX_INSTALL_KEY_SIZE])
{
	size_t offset = 0;
	uint8_t extra;

	while (offset < AUX_INSTALL_KEY_SIZE) {
		ssize_t received = read(fd, key + offset,
			AUX_INSTALL_KEY_SIZE - offset);

		if (received <= 0)
			return -EIO;
		offset += (size_t)received;
	}
	if (read(fd, &extra, 1) != 0)
		return -EINVAL;
	return 0;
}

static int trust_lookup(void *context, const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	struct auxfs_trust_store *store = context;
	char hex[AUX_INSTALL_KEY_ID_SIZE * 2 + 1];
	char path[256];
	static const char digits[] = "0123456789abcdef";

	for (size_t index = 0; index < AUX_INSTALL_KEY_ID_SIZE; index++) {
		hex[index * 2] = digits[id[index] >> 4];
		hex[index * 2 + 1] = digits[id[index] & 15];
	}
	hex[sizeof(hex) - 1] = 0;
	if (snprintf(path, sizeof(path), "%s/%s", store->directory, hex) >=
		(ssize_t)sizeof(path))
		return AUX_INSTALL_E_KEY;
	return read_key(path, id, public_key);
}

static void usage(const char *name)
{
	fprintf(stderr, "Usage: %s [--mount PATH] [--cek-key-fd FD]\n", name);
	fputs("       [--stage2-key-fd FD]\n", stderr);
}

static int open_metadata_directory(void)
{
	int root_fd, parent_fd, metadata_fd, error;

	root_fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (root_fd < 0)
		return -errno;
	parent_fd = openat(root_fd, "auxos_meta",
		O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	error = parent_fd < 0 ? -errno : 0;
	close(root_fd);
	if (error)
		return error;
	metadata_fd = openat(parent_fd, "auxinstall",
		O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	error = metadata_fd < 0 ? -errno : metadata_fd;
	close(parent_fd);
	return error;
}

int main(int argc, char **argv)
{
	static const struct option options[] = {
		{ "mount", required_argument, NULL, 'm' },
		{ "cek-key-fd", required_argument, NULL, 'k' },
		{ "stage2-key-fd", required_argument, NULL, 's' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 },
	};
	static struct auxfs_fuse fuse;
	struct auxfs_trust_store trust_store = { .directory = AUXFS_TRUST_DIR };
	const char *mountpoint = AUXFS_MOUNTPOINT;
	uint8_t cek_wrap_key[AUX_INSTALL_KEY_SIZE] = {0};
	uint8_t stage2_key[AUX_INSTALL_KEY_SIZE] = {0};
	int cek_key_fd = -1;
	int stage2_key_fd = -1;
	int option;
	int result;
	bool first_install = false;
	uint64_t floor = 0;
	struct rlimit core = {0};

	if (setrlimit(RLIMIT_CORE, &core) < 0 ||
		prctl(PR_SET_DUMPABLE, 0UL, 0UL, 0UL, 0UL) < 0)
		return 1;

	while ((option = getopt_long(argc, argv, "m:fk:s:h", options, NULL)) != -1) {
		if (option == 'm')
			mountpoint = optarg;
		else if (option == 'f')
			first_install = true;
		else if (option == 'k') {
			char *end;
			unsigned long value = strtoul(optarg, &end, 10);

			if (!optarg[0] || *end || value > INT_MAX) {
				usage(argv[0]);
				return 2;
			}
			cek_key_fd = (int)value;
		} else if (option == 's') {
			char *end;
			unsigned long value = strtoul(optarg, &end, 10);

			if (!optarg[0] || *end || value > INT_MAX) {
				usage(argv[0]);
				return 2;
			}
			stage2_key_fd = (int)value;
		} else if (option == 'h') {
			usage(argv[0]);
			return 0;
		} else {
			usage(argv[0]);
			return 2;
		}
	}
	if (optind != argc || strcmp(mountpoint, AUXFS_MOUNTPOINT)) {
		usage(argv[0]);
		return 2;
	}
	if (geteuid() != 0) {
		result = auxfs_mount_proxy_relay(first_install);
		if (result < 0) {
			if (result == -EPIPE)
				fputs("auxfs: mount helper rejected or closed the relay\n", stderr);
			else
				fprintf(stderr, "auxfs: provider relay failed: %s\n",
					strerror(-result));
		}
		return result < 0 ? 1 : 0;
	}
	result = auxfs_provider_start(&fuse.provider, STDIN_FILENO, STDOUT_FILENO);
	if (result < 0) {
		fprintf(stderr, "auxfs: provider handshake failed: %s\n",
			strerror(-result));
		auxfs_provider_destroy(&fuse.provider);
		return 1;
	}
	if (cek_key_fd >= 0) {
		result = read_secret_fd(cek_key_fd, cek_wrap_key);
		close(cek_key_fd);
		cek_key_fd = -1;
		if (result < 0) {
			fprintf(stderr, "auxfs: invalid content-key descriptor\n");
			aux_install_wipe(cek_wrap_key, sizeof(cek_wrap_key));
			auxfs_provider_destroy(&fuse.provider);
			return 1;
		}
		result = auxfs_provider_set_cek_wrap_key(&fuse.provider,
			cek_wrap_key);
		aux_install_wipe(cek_wrap_key, sizeof(cek_wrap_key));
		if (result < 0) {
			auxfs_provider_destroy(&fuse.provider);
			return 1;
		}
	}
	if (stage2_key_fd >= 0) {
		result = read_secret_fd(stage2_key_fd, stage2_key);
		close(stage2_key_fd);
		stage2_key_fd = -1;
		if (result < 0) {
			fprintf(stderr, "auxfs: invalid stage2-key descriptor\n");
			aux_install_wipe(stage2_key, sizeof(stage2_key));
			auxfs_provider_destroy(&fuse.provider);
			return 1;
		}
		result = auxfs_provider_set_stage2_key(&fuse.provider, stage2_key);
		aux_install_wipe(stage2_key, sizeof(stage2_key));
		if (result < 0) {
			auxfs_provider_destroy(&fuse.provider);
			return 1;
		}
	}
	{
		int metadata_fd = open_metadata_directory();

		if (metadata_fd < 0)
			result = metadata_fd;
		else {
			result = aux_install_meta_check_durable(metadata_fd);
			if (!result)
				result = aux_install_meta_read_floor(metadata_fd, &floor);
			if (result == -ENOENT && first_install) {
				result = aux_install_meta_is_pristine(metadata_fd);
				if (!result)
					floor = 0;
			}
			close(metadata_fd);
		}
		if (result > 0)
			result = -result;
		if (result) {
			if (result == -ENOENT)
				fputs("auxfs: version floor is missing\n", stderr);
			else
				fprintf(stderr, "auxfs: version floor unavailable (error %d)\n",
					-result);
			auxfs_provider_destroy(&fuse.provider);
			return 1;
		}
	}
	result = auxfs_provider_verify_manifest(&fuse.provider, floor,
		trust_lookup, &trust_store);
	if (result < 0) {
		fprintf(stderr, "auxfs: manifest verification failed (error %d)\n",
			-result);
		auxfs_provider_destroy(&fuse.provider);
		return 1;
	}
	result = auxfs_fuse_run(&fuse, mountpoint);
	if (result < 0)
		fprintf(stderr, "auxfs: %s\n", strerror(-result));
	auxfs_provider_destroy(&fuse.provider);
	return result < 0 ? 1 : 0;
}
