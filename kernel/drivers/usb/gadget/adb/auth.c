// SPDX-License-Identifier: LGPL-3.0-or-later
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/crypt/hwrng.h>
#include <kernel/fs/filesystem.h>
#include "adb.h"

int adb_auth_challenge(adb_state *state)
{
	int r;

	state->challenge_pending = false;
	/* A reconnecting host may still sign the challenge the previous
	 * connection left queued; keep it valid until a signature matches. */
	if (!state->token_valid) {
		r = hwrng_read_random(state->token, sizeof(state->token), true);
		if (r)
			return r;
		state->token_valid = true;
	}
	r = adb_queue_message(state, ADB_COMMAND_AUTH, 1, 0, state->token,
			      sizeof(state->token));
	if (!r)
		state->challenge_pending = true;
	return r;
}

static int adb_base64_value(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool adb_decode_key(const char *line, size_t length, uint8_t *key)
{
	uint32_t accumulator = 0;
	unsigned int bits = 0;
	size_t count = 0, at = 0;

	/* A 524-byte Android public key is exactly 700 base64 characters. */
	if (length < 700 || line[699] != '=' ||
	    (length > 700 && line[700] != ' ' && line[700] != '\t' &&
	     line[700] != '\r'))
		return false;
	for (; at < 699; at++) {
		int value = adb_base64_value(line[at]);

		if (value < 0)
			return false;
		accumulator = accumulator << 6 | value;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (count == ADB_RSA_KEY_SIZE)
				return false;
			key[count++] = accumulator >> bits;
		}
	}
	return count == ADB_RSA_KEY_SIZE && !(accumulator & 3);
}

bool adb_auth_verify(const uint8_t *token, const void *signature, size_t length)
{
	uint8_t key[ADB_RSA_KEY_SIZE];
	char *keys = NULL;
	file *fo = NULL;
	size_t size = 0, read = 0;
	bool valid = false;
	int r;

	if (length != ADB_RSA_SIGNATURE_SIZE || !signature)
		return false;
	r = file_open(NULL, &fo, "/etc/adb/adb_keys",
		      FILE_READ | FILE_NOFOLLOW);
	if (r || fo->type != FILE_NORMAL || file_get_size(fo, &size) || !size ||
	    size > 32768)
		goto done;
	keys = malloc(size);
	if (!keys)
		goto done;
	while (read < size) {
		size_t used = 0;

		r = file_read(fo, keys + read, size - read, &used);
		if (r || !used)
			goto done;
		read += used;
	}
	for (size_t at = 0; at < size;) {
		char *newline = memchr(keys + at, '\n', size - at);
		size_t line = newline ? (size_t)(newline - keys - at) :
					size - at;

		if (adb_decode_key(keys + at, line, key) &&
		    adb_rsa_verify(key, signature, token)) {
			valid = true;
			break;
		}
		at += line + 1;
	}
done:
	file_unref(fo);
	free(keys);
	return valid;
}
