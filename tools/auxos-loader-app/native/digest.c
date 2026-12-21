// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <mbedtls/sha256.h>
#include "digest.h"

int akl_sha256(const void *data, size_t len, uint8_t out[32])
{
	return mbedtls_sha256(data, len, out, 0);
}

int akl_hex_sha256(const uint8_t digest[32], char out[65])
{
	static const char hex[] = "0123456789abcdef";

	for (size_t i = 0; i < 32; i++) {
		out[i * 2] = hex[digest[i] >> 4];
		out[i * 2 + 1] = hex[digest[i] & 15];
	}
	out[64] = 0;
	return 0;
}

int akl_verify_sha256(const void *data, size_t len, const char *expected)
{
	uint8_t digest[32];
	char actual[65];
	int r;

	if (!expected)
		return -EINVAL;
	r = akl_sha256(data, len, digest);

	if (r)
		return r;
	akl_hex_sha256(digest, actual);
	if (strlen(expected) != 64 || strcasecmp(expected, actual))
		return -EBADMSG;
	return 0;
}

bool akl_hex_is_sha256(const char *digest)
{
	if (!digest || strlen(digest) != 64)
		return false;
	for (size_t i = 0; i < 64; i++)
		if (!((digest[i] >= '0' && digest[i] <= '9') ||
		      (digest[i] >= 'a' && digest[i] <= 'f') ||
		      (digest[i] >= 'A' && digest[i] <= 'F')))
			return false;
	return true;
}
