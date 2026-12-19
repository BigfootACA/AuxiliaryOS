/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../auxfs.h"

#ifdef AUXFS_FLOOR_TEST_SPLIT_READER
#define test_read_floor auxfs_read_floor
#else
#define main auxfs_test_auxfs_main
#include "../main.c"
#undef main
#define test_read_floor read_floor
#endif

#include <auxinstall/manifest.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned checks, failures;

static void check(int ok, const char *name)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL auxfs floor: %s\n", name);
	}
}

static int write_file(const void *data, size_t size)
{
	const uint8_t *bytes = data;
	int fd = open(AUX_INSTALL_VERSION_FLOOR_PATH,
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);

	if (fd < 0)
		return -errno;
	while (size) {
		ssize_t written = write(fd, bytes, size);

		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0) {
			int error = written < 0 ? -errno : -EIO;
			close(fd);
			return error;
		}
		bytes += written;
		size -= (size_t)written;
	}
	return close(fd) ? -errno : 0;
}

static int ensure_floor_directory(void)
{
	char directory[sizeof(AUX_INSTALL_VERSION_FLOOR_PATH)];
	char *slash;
	size_t length = strlen(AUX_INSTALL_VERSION_FLOOR_PATH);

	if (length >= sizeof(directory))
		return -ENAMETOOLONG;
	memcpy(directory, AUX_INSTALL_VERSION_FLOOR_PATH, length + 1);
	if (!(slash = strrchr(directory, '/')))
		return -EINVAL;
	*slash = 0;
	for (char *at = directory + 1;; at++) {
		char saved;

		if (*at && *at != '/')
			continue;
		saved = *at;
		*at = 0;
		if (mkdir(directory, 0700) && errno != EEXIST)
			return -errno;
		*at = saved;
		if (!saved)
			break;
	}
	return 0;
}

int main(void)
{
	uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE + 1];
	uint64_t floor = 99;

	if (ensure_floor_directory())
		return 1;
	unlink(AUX_INSTALL_VERSION_FLOOR_PATH);
	check(test_read_floor(&floor) == -ENOENT,
		"a missing floor file is rejected");
	aux_install_version_floor_encode(record, 0);
	record[20] ^= 1;
	check(!write_file(record, AUX_INSTALL_VERSION_FLOOR_SIZE) &&
	      test_read_floor(&floor) == -EINVAL,
		"a damaged floor digest is rejected");
	aux_install_version_floor_encode(record, 0);
	record[AUX_INSTALL_VERSION_FLOOR_SIZE] = 0;
	check(!write_file(record, sizeof(record)) && test_read_floor(&floor) == -EINVAL,
		"a floor with trailing bytes is rejected");
	check(!write_file(record, AUX_INSTALL_VERSION_FLOOR_SIZE) &&
	      !test_read_floor(&floor) && floor == 0,
		"a complete zero floor record is accepted");
	printf("auxfs floor: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
