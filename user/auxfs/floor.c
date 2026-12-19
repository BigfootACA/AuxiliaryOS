/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "auxfs.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

int auxfs_read_floor(uint64_t *floor)
{
	uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE];
	struct stat info;
	uint8_t extra;
	int fd;
	size_t offset = 0;
	ssize_t size;

	if (!floor)
		return -EINVAL;
	fd = open(AUX_INSTALL_VERSION_FLOOR_PATH,
		O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &info)) {
		int error = errno;
		close(fd);
		return -error;
	}
	if (!S_ISREG(info.st_mode) || info.st_size != sizeof(record)) {
		close(fd);
		return -EINVAL;
	}
	while (offset < sizeof(record)) {
		size = read(fd, record + offset, sizeof(record) - offset);
		if (size < 0 && errno == EINTR)
			continue;
		if (size < 0) {
			int error = errno;
			close(fd);
			return -error;
		}
		if (!size) {
			close(fd);
			return -EINVAL;
		}
		offset += (size_t)size;
	}
	size = read(fd, &extra, 1);
	if (size < 0) {
		int error = errno;
		close(fd);
		return -error;
	}
	if (size) {
		close(fd);
		return -EINVAL;
	}
	close(fd);
	if (aux_install_version_floor_decode(record, sizeof(record), floor) != AUX_INSTALL_OK)
		return -EINVAL;
	return 0;
}
