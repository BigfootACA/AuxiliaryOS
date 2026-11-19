/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdc/crc.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "image.h"

static unsigned le16(const uint8_t *p)
{
	return p[0] | (unsigned)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
	return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static int exact(int fd, uint8_t *data, size_t len)
{
	while (len) {
		ssize_t n = read(fd, data, len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return n < 0 ? errno : EBADMSG;
		data += n;
		len -= n;
	}
	return 0;
}

static int extension(int fd, size_t len)
{
	uint8_t buf[256];
	while (len) {
		size_t n = len < sizeof(buf) ? len : sizeof(buf);
		int error = exact(fd, buf, n);
		if (error)
			return error;
		len -= n;
	}
	return 0;
}

enum { RAW = 0xcac1, FILL, SKIP, CHECK };

static int chunk(int fd, struct image_output *out, unsigned header_size,
		 uint32_t block_size, uint64_t remaining, uint32_t *crc)
{
	uint8_t header[12], word[4];
	int error = exact(fd, header, sizeof(header));
	if (error)
		return error;
	unsigned kind = le16(header);
	uint64_t bytes = (uint64_t)le32(header + 4) * block_size;
	uint32_t total = le32(header + 8);
	if (total < header_size || bytes > remaining)
		return EBADMSG;
	uint32_t payload = total - header_size;
	if ((error = extension(fd, header_size - sizeof(header))))
		return error;
	switch (kind) {
	case CHECK:
		if (bytes || payload != 4)
			return EBADMSG;
		if ((error = exact(fd, word, sizeof(word))))
			return error;
		return le32(word) == *crc ? 0 : EBADMSG;
	case RAW:
		if (payload != bytes)
			return EBADMSG;
		break;
	case FILL:
		if (payload != 4)
			return EBADMSG;
		if ((error = exact(fd, word, sizeof(word))))
			return error;
		for (size_t i = 0; i < sizeof(out->buffer); i += 4)
			memcpy(out->buffer + i, word, 4);
		break;
	case SKIP:
		if (payload)
			return EBADMSG;
		memset(out->buffer, 0, sizeof(out->buffer));
		break;
	default:
		return EBADMSG;
	}
	while (bytes) {
		size_t n = bytes < sizeof(out->buffer) ? (size_t)bytes : sizeof(out->buffer);
		if (kind == RAW && (error = exact(fd, out->buffer, n)))
			return error;
		*crc = crc32_update(*crc, out->buffer, n);
		if ((error = image_emit(out, kind == SKIP ? NULL : out->buffer, n)))
			return error;
		bytes -= n;
	}
	return 0;
}

int sparse_image(int fd, struct image_output *out)
{
	uint8_t header[28], extra;
	uint32_t crc = 0;
	int error = exact(fd, header, sizeof(header));
	if (error)
		return error;
	unsigned file_size = le16(header + 8), chunk_size = le16(header + 10);
	uint32_t block = le32(header + 12), chunks = le32(header + 20);
	uint64_t bytes = (uint64_t)block * le32(header + 16);
	if (le32(header) != 0xed26ff3a || le16(header + 4) != 1 ||
	    file_size < sizeof(header) || chunk_size < 12 ||
	    !block || (block & 3) || !bytes || !chunks)
		return EBADMSG;
	if (bytes > out->capacity)
		return EFBIG;
	if ((error = extension(fd, file_size - sizeof(header))))
		return error;
	for (uint32_t i = 0; i < chunks; i++) {
		error = chunk(fd, out, chunk_size, block, bytes - out->offset, &crc);
		if (error)
			return error;
	}
	if (out->offset != bytes || (le32(header + 24) && crc != le32(header + 24)))
		return EBADMSG;
	ssize_t n;
	do n = read(fd, &extra, 1); while (n < 0 && errno == EINTR);
	return n == 0 ? 0 : n < 0 ? errno : EBADMSG;
}
