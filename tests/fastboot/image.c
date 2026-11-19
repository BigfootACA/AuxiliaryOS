/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../user/fastboot/image.h"

/* Sparse v1 with header extensions, RAW, FILL, DONT_CARE and running CRC. */
static uint8_t fixture[28 + 16 + 16 + 12 + 16];
struct capture {
	uint8_t bytes[16];
	unsigned writes, holes;
};

static int capture(void *priv, uint64_t at, const uint8_t *data, size_t size)
{
	struct capture *cap = priv;
	assert(at <= sizeof(cap->bytes) && size <= sizeof(cap->bytes) - at);
	if (data) {
		memcpy(cap->bytes + at, data, size);
		cap->writes++;
	} else {
		cap->holes++;
	}
	return 0;
}

static int run(FILE *file, uint64_t capacity, struct capture *cap)
{
	uint64_t written;
	rewind(file);
	struct image_output output = {
		.emit = capture, .ctx = cap, .capacity = capacity
	};
	(void)written;
	return sparse_image(fileno(file), &output);
}

int main(void)
{
	struct capture cap = {0};
	const uint8_t expected[] = {1,2,3,4,5,6,7,8,5,6,7,8,42,42,42,42};
	FILE *file = tmpfile();
	assert(file);
	memset(cap.bytes, 42, sizeof(cap.bytes));
	memset(fixture, 0, sizeof(fixture));
	fixture[0] = 0x3a; fixture[1] = 0xff; fixture[2] = 0x26; fixture[3] = 0xed;
	fixture[4] = 1; fixture[8] = 28; fixture[10] = 12;
	fixture[12] = 4; fixture[16] = 4; fixture[20] = 4;
	uint8_t *p = fixture + 28;
	p[0] = 0xc1; p[1] = 0xca; p[4] = 1; p[8] = 16;
	p[12] = 1; p[13] = 2; p[14] = 3; p[15] = 4; p += 16;
	p[0] = 0xc2; p[1] = 0xca; p[4] = 2; p[8] = 16;
	p[12] = 5; p[13] = 6; p[14] = 7; p[15] = 8; p += 16;
	p[0] = 0xc3; p[1] = 0xca; p[4] = 1; p[8] = 12; p += 12;
	p[0] = 0xc4; p[1] = 0xca; p[8] = 16;
	/* Independent IEEE CRC-32, including four logical zero bytes. */
	uint32_t crc = 0xffffffff;
	for (unsigned i = 0; i < sizeof(expected); i++) {
		crc ^= i < 12 ? expected[i] : 0;
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ (0xedb88320U & -(crc & 1U));
	}
	crc = ~crc;
	for (int i = 0; i < 4; i++)
		fixture[sizeof(fixture)-4+i] = crc >> (8*i);
	assert(fwrite(fixture, 1, sizeof(fixture), file) == sizeof(fixture));
	int first = run(file, sizeof(expected), &cap);
	assert(!first);
	assert(cap.holes && !memcmp(cap.bytes, expected, sizeof(expected)));
	cap.writes = cap.holes = 0;
	assert(run(file, sizeof(expected)-1, &cap) == EFBIG);
	assert(!cap.writes && !cap.holes);
	fixture[sizeof(fixture)-1] ^= 1;
	assert(fseek(file, sizeof(fixture) - 1, SEEK_SET) == 0);
	fputc(fixture[sizeof(fixture)-1], file);
	rewind(file);
	assert(run(file, sizeof(expected), &cap) == EBADMSG);
	fixture[sizeof(fixture)-1] ^= 1;
	assert(fseek(file, sizeof(fixture) - 1, SEEK_SET) == 0);
	fputc(fixture[sizeof(fixture)-1], file);
	rewind(file);
	assert(fseek(file, 0, SEEK_END) == 0);
	fputc(0, file);
	assert(run(file, sizeof(expected), &cap) != 0);
	fclose(file);
	puts("sparse expansion, holes, capacity and CRC passed");
}
