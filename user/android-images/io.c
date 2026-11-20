/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "io.h"
#include <errno.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <unistd.h>

int image_io(int fd, uint64_t at, void *buf, size_t size, int writing)
{
	unsigned char *p = buf;

	while (size) {
		ssize_t n = writing ? pwrite(fd, p, size, at) : pread(fd, p, size, at);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return n ? errno : EIO;
		at += n;
		p += n;
		size -= n;
	}
	return 0;
}

int image_size(int fd, uint64_t *size, int reset)
{
	struct stat st;

	if (lseek(fd, 0, SEEK_SET) < 0 && reset)
		return errno;
	if (fstat(fd, &st))
		return errno;
	if (S_ISREG(st.st_mode) && st.st_size >= 0) {
		*size = st.st_size;
		return 0;
	}
	if (!S_ISBLK(st.st_mode))
		return ENOTSUP;
	/* Linux BLKGETSIZE64 */
	return ioctl(fd, 0x80081272U, size) < 0 ? errno : 0;
}
