/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef FASTBOOT_IMAGE_H
#define FASTBOOT_IMAGE_H

#include <stddef.h>
#include <stdint.h>

/* A null data pointer describes a DONT_CARE extent which must be preserved. */
typedef int (*fastboot_emit)(void *, uint64_t, const uint8_t *, size_t);

struct image_output {
	fastboot_emit emit;
	void *ctx;
	uint64_t offset, capacity;
	uint8_t buffer[32768];
};

int image_emit(struct image_output *out, const uint8_t *data, size_t len);
int sparse_image(int fd, struct image_output *out);
int compressed_image(int fd, struct image_output *out, const void *prefix,
		     size_t len, uint64_t output_limit, uint64_t codec_limit);
int fastboot_image(int fd, uint64_t capacity, uint64_t output_limit,
		   uint64_t codec_limit, fastboot_emit emit, void *ctx,
		   uint64_t *length);
#endif
