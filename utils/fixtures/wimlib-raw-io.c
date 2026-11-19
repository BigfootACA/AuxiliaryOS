/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	static uint8_t data[256 * 1024], readback[sizeof(data)];
	const off_t offset = 1024 * 1024;
	int fd = open("/dev/disk/by-partlabel/WIM-TARGET", O_RDWR);
	if (fd >= 0) {
		for (size_t i = 0; i < sizeof(data); i++)
			data[i] = (uint8_t)(i ^ (i >> 8) ^ (i >> 16));
		if (pwrite(fd, data, sizeof(data), offset) == sizeof(data) && !fsync(fd) &&
		    pread(fd, readback, sizeof(readback), offset) == sizeof(readback) &&
		    !memcmp(data, readback, sizeof(data))) {
			puts("WIMLIB_RESULT status=0 raw-aligned-256KiB");
			return 0;
		}
	}
	fputs("raw 256 KiB I/O failed\n", stderr);
	return 1;
}
