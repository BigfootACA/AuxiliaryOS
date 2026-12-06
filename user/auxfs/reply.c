// SPDX-License-Identifier: LGPL-3.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "auxfs.h"

#include <errno.h>
#include <linux/fuse.h>
#include <sys/uio.h>

int auxfs_fuse_reply(int fd, uint64_t unique, int error, const void *data,
	size_t length)
{
	fuse_out_header header = {
		.len = sizeof(header) + length,
		.error = error ? -error : 0,
		.unique = unique,
	};
	struct iovec vector[2] = {
		{ .iov_base = &header, .iov_len = sizeof(header) },
		{ .iov_base = (void *)data, .iov_len = length },
	};
	ssize_t written;

	do {
		written = writev(fd, vector, length ? 2 : 1);
	} while (written < 0 && errno == EINTR);
	return written == (ssize_t)header.len ? 0 : -EIO;
}

int auxfs_fuse_request_is_oneway(uint32_t opcode)
{
	return opcode == FUSE_FORGET || opcode == FUSE_BATCH_FORGET ||
		opcode == FUSE_INTERRUPT;
}
