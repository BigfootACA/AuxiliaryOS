/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "auxfs.h"

#include <auxinstall/provider.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

struct json_cursor {
	const unsigned char *next;
	const unsigned char *end;
};

static void json_space(struct json_cursor *cursor)
{
	while (cursor->next < cursor->end &&
	       (*cursor->next == ' ' || *cursor->next == '\n' ||
		*cursor->next == '\r' || *cursor->next == '\t'))
		cursor->next++;
}

static int json_string(struct json_cursor *cursor, char *output, size_t capacity,
	size_t *length)
{
	const unsigned char *start;
	size_t used = 0;

	json_space(cursor);
	if (cursor->next == cursor->end || *cursor->next++ != '"')
		return -EINVAL;
	start = cursor->next;
	while (cursor->next < cursor->end && *cursor->next != '"') {
		unsigned char value = *cursor->next++;

		if (value == '\\' || value < 0x20)
			return -EINVAL;
		if (used + 1 >= capacity)
			return -E2BIG;
		output[used++] = (char)value;
	}
	if (cursor->next == cursor->end || *cursor->next++ != '"')
		return -EINVAL;
	(void)start;
	output[used] = 0;
	*length = used;
	return 0;
}

static int json_string_skip(struct json_cursor *cursor)
{
	json_space(cursor);
	if (cursor->next == cursor->end || *cursor->next++ != '"')
		return -EINVAL;
	while (cursor->next < cursor->end && *cursor->next != '"') {
		if (*cursor->next == '\\') {
			cursor->next++;
			if (cursor->next == cursor->end)
				return -EINVAL;
			cursor->next++;
		} else if (*cursor->next < 0x20) {
			return -EINVAL;
		} else {
			cursor->next++;
		}
	}
	if (cursor->next == cursor->end)
		return -EINVAL;
	cursor->next++;
	return 0;
}

static int json_key(struct json_cursor *cursor, char *key, size_t capacity)
{
	size_t length;
	int result = json_string(cursor, key, capacity, &length);

	if (result < 0)
		return result;
	json_space(cursor);
	if (cursor->next == cursor->end || *cursor->next++ != ':')
		return -EINVAL;
	return 0;
}

static int json_number(struct json_cursor *cursor, uint64_t *value)
{
	uint64_t result = 0;
	int digits = 0;

	json_space(cursor);
	while (cursor->next < cursor->end && isdigit(*cursor->next)) {
		unsigned digit = (unsigned)(*cursor->next++ - '0');

		if (result > (UINT64_MAX - digit) / 10)
			return -EOVERFLOW;
		result = result * 10 + digit;
		digits = 1;
	}
	if (!digits)
		return -EINVAL;
	*value = result;
	return 0;
}

static int json_skip(struct json_cursor *cursor, unsigned depth)
{
	json_space(cursor);
	if (cursor->next == cursor->end || depth > 8)
		return -EINVAL;
	if (*cursor->next == '"')
		return json_string_skip(cursor);
	if (isdigit(*cursor->next)) {
		uint64_t value;
		return json_number(cursor, &value);
	}
	if (*cursor->next == '{' || *cursor->next == '[') {
		unsigned char open = *cursor->next++;
		unsigned char close = open == '{' ? '}' : ']';
		int first = 1;

		for (;;) {
			json_space(cursor);
			if (cursor->next == cursor->end)
				return -EINVAL;
			if (*cursor->next == close) {
				cursor->next++;
				return 0;
			}
			if (!first) {
				if (*cursor->next++ != ',')
					return -EINVAL;
				json_space(cursor);
			}
			if (open == '{' && json_string_skip(cursor) < 0)
				return -EINVAL;
			if (open == '{') {
				json_space(cursor);
				if (cursor->next == cursor->end || *cursor->next++ != ':')
					return -EINVAL;
			}
			if (json_skip(cursor, depth + 1) < 0)
				return -EINVAL;
			first = 0;
		}
	}
	if (cursor->end - cursor->next >= 4 &&
	    !memcmp(cursor->next, "true", 4)) {
		cursor->next += 4;
		return 0;
	}
	if (cursor->end - cursor->next >= 5 &&
	    !memcmp(cursor->next, "false", 5)) {
		cursor->next += 5;
		return 0;
	}
	if (cursor->end - cursor->next >= 4 &&
	    !memcmp(cursor->next, "null", 4)) {
		cursor->next += 4;
		return 0;
	}
	return -EINVAL;
}

static int json_hex(struct json_cursor *cursor, uint8_t *output, size_t bytes)
{
	char text[AUX_INSTALL_SHA256_SIZE * 2 + 1];
	size_t length;

	if (json_string(cursor, text, sizeof(text), &length) < 0 ||
	    length != bytes * 2)
		return -EINVAL;
	for (size_t index = 0; index < bytes; index++) {
		unsigned high, low;

		high = text[index * 2];
		low = text[index * 2 + 1];
		if (!isxdigit(high) || !isxdigit(low) ||
		    (isalpha(high) && isupper(high)) ||
		    (isalpha(low) && isupper(low)))
			return -EINVAL;
		high = isdigit(high) ? high - '0' : high - 'a' + 10;
		low = isdigit(low) ? low - '0' : low - 'a' + 10;
		output[index] = (uint8_t)(high * 16 + low);
	}
	return 0;
}

static int json_file(struct auxfs_catalog *catalog, struct json_cursor *cursor,
	uint64_t expected_index)
{
	char key[32], name[AUXFS_NAME_LIMIT + 1], kind[16];
	size_t name_length = 0, kind_length = 0;
	uint64_t index = UINT64_MAX, size = 0, cipher_size = 0;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];
	int have_name = 0, have_kind = 0, have_size = 0, have_cipher_size = 0;
	int have_digest = 0, first = 1;

	json_space(cursor);
	if (cursor->next == cursor->end || *cursor->next++ != '{')
		return -EINVAL;
	for (;;) {
		json_space(cursor);
		if (cursor->next == cursor->end)
			return -EINVAL;
		if (*cursor->next == '}') {
			cursor->next++;
			break;
		}
		if (!first) {
			if (*cursor->next++ != ',')
				return -EINVAL;
			if (json_key(cursor, key, sizeof(key)) < 0)
				return -EINVAL;
		} else if (json_key(cursor, key, sizeof(key)) < 0) {
			return -EINVAL;
		}
		if (!strcmp(key, "index")) {
			if (json_number(cursor, &index) < 0)
				return -EINVAL;
		} else if (!strcmp(key, "name")) {
			if (json_string(cursor, name, sizeof(name), &name_length) < 0)
				return -EINVAL;
			have_name = 1;
		} else if (!strcmp(key, "kind")) {
			if (json_string(cursor, kind, sizeof(kind), &kind_length) < 0)
				return -EINVAL;
			have_kind = 1;
		} else if (!strcmp(key, "size")) {
			if (json_number(cursor, &size) < 0)
				return -EINVAL;
			have_size = 1;
		} else if (!strcmp(key, "cipher_size")) {
			if (json_number(cursor, &cipher_size) < 0)
				return -EINVAL;
			have_cipher_size = 1;
		} else if (!strcmp(key, "cipher_sha256")) {
			if (json_hex(cursor, digest, sizeof(digest)) < 0)
				return -EINVAL;
			have_digest = 1;
		} else if (json_skip(cursor, 0) < 0) {
			return -EINVAL;
		}
		first = 0;
	}
	if (!have_name || !have_kind || !have_size || !have_cipher_size ||
	    !have_digest || index != expected_index)
		return -EINVAL;
	{
		enum auxfs_file_kind file_kind;
		int result;

		if (!strcmp(kind, "plain"))
			file_kind = AUXFS_FILE_PLAIN;
		else if (!strcmp(kind, "chunked"))
			file_kind = AUXFS_FILE_CHUNKED;
		else if (!strcmp(kind, "sealed"))
			file_kind = AUXFS_FILE_SEALED;
		else
			return -EINVAL;
		result = auxfs_catalog_add(catalog, name, name_length, file_kind,
			size, cipher_size);
		if (result < 0)
			return result;
		memcpy(catalog->files[catalog->count - 1].cipher_sha256, digest,
			sizeof(digest));
		return 0;
	}
}

int auxfs_catalog_parse_files(struct auxfs_catalog *catalog,
	const void *payload, size_t length)
{
	struct json_cursor cursor = {
		.next = payload,
		.end = (const unsigned char *)payload + length,
	};
	char key[16];
	int first = 1, found_files = 0;

	if (!catalog || !payload || !length)
		return -EINVAL;
	memset(catalog, 0, sizeof(*catalog));
	for (;;) {
		json_space(&cursor);
		if (cursor.next == cursor.end || *cursor.next++ != '{')
			return -EINVAL;
		break;
	}
	for (;;) {
		json_space(&cursor);
		if (cursor.next == cursor.end)
			return -EINVAL;
		if (*cursor.next == '}') {
			cursor.next++;
			break;
		}
		if (!first) {
			if (*cursor.next++ != ',')
				return -EINVAL;
		}
		if (json_key(&cursor, key, sizeof(key)) < 0)
			return -EINVAL;
		if (strcmp(key, "files")) {
			if (json_skip(&cursor, 0) < 0)
				return -EINVAL;
		} else {
			uint64_t index = 0;
			json_space(&cursor);
			if (cursor.next == cursor.end || *cursor.next++ != '[')
				return -EINVAL;
			for (;;) {
				json_space(&cursor);
				if (cursor.next == cursor.end)
					return -EINVAL;
				if (*cursor.next == ']') {
					cursor.next++;
					break;
				}
				if (index && *cursor.next++ != ',')
					return -EINVAL;
				if (json_file(catalog, &cursor, index++) < 0)
					return -EINVAL;
			}
			found_files = 1;
		}
		first = 0;
	}
	json_space(&cursor);
	if (cursor.next != cursor.end || !found_files || !catalog->count ||
	    !auxfs_catalog_find(catalog, AUX_PROVIDER_MANIFEST_NAME,
		strlen(AUX_PROVIDER_MANIFEST_NAME)))
		return -EINVAL;
	catalog->enforcing = 0;
	return 0;
}
