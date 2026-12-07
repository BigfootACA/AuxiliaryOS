// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/meta.h>
#include <auxinstall/provider.h>
#include <auxinstall/service.h>
#include <string.h>

static void spaces(struct aux_cursor *cursor)
{
	while (cursor->size && strchr(" \r\n\t", cursor->data[0]))
		aux_take(cursor, 1);
}

static bool token(struct aux_cursor *cursor, const char *text)
{
	spaces(cursor);
	return aux_literal(cursor, text);
}

static bool json_string(struct aux_cursor *cursor, struct aux_install_bytes *text)
{
	const uint8_t *start;

	*text = (struct aux_install_bytes){0};
	if (!token(cursor, "\""))
		return false;
	start = cursor->data;
	while (cursor->size) {
		uint8_t c = aux_take(cursor, 1).data[0];

		if (c == '"') {
			*text = (struct aux_install_bytes){start, cursor->data - start - 1};
			return true;
		}
		if (c < 0x20)
			return false;
		if (c != '\\')
			continue;
		if (!cursor->size)
			return false;
		c = aux_take(cursor, 1).data[0];
		if (c == 'u') {
			for (unsigned i = 0; i < 4; i++) {
				if (!cursor->size ||
				    !strchr("0123456789abcdefABCDEF", aux_take(cursor, 1).data[0]))
					return false;
			}
		} else if (!strchr("\"\\/bfnrt", c)) {
			return false;
		}
	}
	return false;
}

static bool text_is(struct aux_install_bytes text, const char *value)
{
	return text.size == strlen(value) && !memcmp(text.data, value, text.size);
}

static bool digits(struct aux_cursor *cursor)
{
	size_t size = 0;

	while (size < cursor->size && cursor->data[size] >= '0' && cursor->data[size] <= '9')
		size++;
	aux_take(cursor, size);
	return size != 0;
}

static bool skip_json(struct aux_cursor *cursor, unsigned depth)
{
	struct aux_install_bytes unused;

	if (!depth)
		return false;
	if (token(cursor, "{")) {
		if (token(cursor, "}"))
			return true;
		do {
			if (!json_string(cursor, &unused) || !token(cursor, ":") ||
			    !skip_json(cursor, depth - 1))
				return false;
		} while (token(cursor, ","));
		return token(cursor, "}");
	}
	if (token(cursor, "[")) {
		if (token(cursor, "]"))
			return true;
		do {
			if (!skip_json(cursor, depth - 1))
				return false;
		} while (token(cursor, ","));
		return token(cursor, "]");
	}
	if (cursor->size && cursor->data[0] == '"')
		return json_string(cursor, &unused);
	if (aux_literal(cursor, "true") || aux_literal(cursor, "false") || aux_literal(cursor, "null"))
		return true;
	aux_literal(cursor, "-");
	if (!aux_literal(cursor, "0") && !digits(cursor))
		return false;
	if (aux_literal(cursor, ".") && !digits(cursor))
		return false;
	if (aux_literal(cursor, "e") || aux_literal(cursor, "E")) {
		if (!aux_literal(cursor, "+"))
			aux_literal(cursor, "-");
		if (!digits(cursor))
			return false;
	}
	return true;
}

static bool json_uint(struct aux_cursor *cursor, uint64_t *value)
{
	spaces(cursor);
	return aux_decimal(cursor, value);
}

static bool file_entry(struct aux_cursor *cursor, struct aux_install_bytes *name,
	uint64_t *index, bool *manifest)
{
	static const char *const fields[] = {
		"index", "name", "role", "kind", "size", "cipher_size", "cipher_sha256",
	};
	struct aux_install_bytes key, value, role = {0}, kind = {0};
	uint64_t size = 0, cipher_size = 0;
	uint8_t hash[AUX_INSTALL_SHA256_SIZE];
	unsigned seen = 0;

	if (!token(cursor, "{"))
		return false;
	do {
		unsigned field;

		if (!json_string(cursor, &key) || !token(cursor, ":"))
			return false;
		for (field = 0; field < sizeof(fields) / sizeof(fields[0]); field++)
			if (text_is(key, fields[field]))
				break;
		if (seen & (1U << field))
			return false;
		switch (field) {
		case 0:
			if (!json_uint(cursor, index) || *index > UINT32_MAX)
				return false;
			break;
		case 1:
			if (!json_string(cursor, name) || !aux_name(*name, AUX_INSTALL_NAME_MAX))
				return false;
			break;
		case 2:
			if (!json_string(cursor, &role) || !aux_name(role, AUX_INSTALL_NAME_MAX))
				return false;
			break;
		case 3:
			if (!json_string(cursor, &kind) ||
			    (!text_is(kind, "plain") && !text_is(kind, "chunked") && !text_is(kind, "sealed")))
				return false;
			break;
		case 4:
			if (!json_uint(cursor, &size))
				return false;
			break;
		case 5:
			if (!json_uint(cursor, &cipher_size))
				return false;
			break;
		case 6:
			if (!json_string(cursor, &value) || !aux_hex(value, hash, sizeof(hash)))
				return false;
			break;
		default:
			if (!skip_json(cursor, 16))
				return false;
			continue;
		}
		seen |= 1U << field;
	} while (token(cursor, ","));
	if (!token(cursor, "}") || seen != 0x7f)
		return false;
	*manifest = text_is(*name, AUX_PROVIDER_MANIFEST_NAME);
	if (*manifest != text_is(role, "manifest"))
		return false;
	if (*manifest && !text_is(kind, "plain"))
		return false;
	return !text_is(kind, "plain") || size == cipher_size;
}

static bool files_array(struct aux_cursor *cursor)
{
	struct aux_install_bytes names[AUX_INSTALL_ARTIFACT_MAX + 1];
	size_t count = 0;
	uint64_t previous = 0;
	bool has_manifest = false;

	if (!token(cursor, "["))
		return false;
	do {
		uint64_t index;
		bool manifest;

		if (count == sizeof(names) / sizeof(names[0]) ||
		    !file_entry(cursor, &names[count], &index, &manifest) ||
		    (count && index <= previous))
			return false;
		for (size_t i = 0; i < count; i++)
			if (names[i].size == names[count].size &&
			    !memcmp(names[i].data, names[count].data, names[i].size))
				return false;
		count++;
		previous = index;
		has_manifest |= manifest;
	} while (token(cursor, ","));
	return has_manifest && token(cursor, "]");
}

int aux_provider_files_validate_json(const void *payload, size_t length)
{
	struct aux_cursor cursor = {payload, length};
	struct aux_install_bytes key;
	bool seen = false;

	if (!payload)
		return AUX_PROVIDER_E_ARGUMENT;
	if (length > AUX_PROVIDER_MAX_FRAME)
		return AUX_PROVIDER_E_LIMIT;
	if (!aux_utf8(payload, length) || !token(&cursor, "{"))
		return AUX_PROVIDER_E_PROTOCOL;
	do {
		if (!json_string(&cursor, &key) || !token(&cursor, ":"))
			return AUX_PROVIDER_E_PROTOCOL;
		if (!text_is(key, "files")) {
			if (!skip_json(&cursor, 16))
				return AUX_PROVIDER_E_PROTOCOL;
		} else {
			if (seen || !files_array(&cursor))
				return AUX_PROVIDER_E_PROTOCOL;
			seen = true;
		}
	} while (token(&cursor, ","));
	if (!seen || !token(&cursor, "}"))
		return AUX_PROVIDER_E_PROTOCOL;
	spaces(&cursor);
	return cursor.size ? AUX_PROVIDER_E_PROTOCOL : AUX_PROVIDER_OK;
}

static bool slot_manifest_partition(struct aux_cursor *cursor, size_t index,
	struct aux_install_slot_manifest_partition *partition)
{
	static const char *const names[AUX_INSTALL_SLOT_PARTITION_COUNT] = {
		"boot", "init_boot", "vendor_boot", "dtbo", "vbmeta",
	};
	struct aux_install_bytes key, value;
	unsigned seen = 0;

	if (!token(cursor, "{"))
		return false;
	do {
		if (!json_string(cursor, &key) || !token(cursor, ":"))
			return false;
		if (text_is(key, "name")) {
			if ((seen & 1U) || !json_string(cursor, &value) ||
				!text_is(value, names[index]))
				return false;
			seen |= 1U;
		} else if (text_is(key, "image_bytes")) {
			if ((seen & 2U) || !json_uint(cursor, &partition->image_bytes))
				return false;
			seen |= 2U;
		} else if (text_is(key, "image_sha256")) {
			if ((seen & 4U) || !json_string(cursor, &value) ||
				!aux_hex(value, partition->image_sha256,
					sizeof(partition->image_sha256)))
				return false;
			seen |= 4U;
		} else if (text_is(key, "partition_bytes")) {
			if ((seen & 8U) ||
				!json_uint(cursor, &partition->partition_bytes))
				return false;
			seen |= 8U;
		} else if (text_is(key, "partition_sha256")) {
			if ((seen & 16U) || !json_string(cursor, &value) ||
				!aux_hex(value, partition->partition_sha256,
					sizeof(partition->partition_sha256)))
				return false;
			seen |= 16U;
		} else {
			return false;
		}
	} while (token(cursor, ","));
	return token(cursor, "}") && seen == 31U && partition->image_bytes &&
		partition->partition_bytes >= partition->image_bytes;
}

static bool slot_manifest_partitions(struct aux_cursor *cursor,
	struct aux_install_slot_manifest *manifest)
{
	if (!token(cursor, "["))
		return false;
	for (size_t index = 0; index < AUX_INSTALL_SLOT_PARTITION_COUNT; index++)
		if ((index && !token(cursor, ",")) ||
			!slot_manifest_partition(cursor, index, &manifest->partitions[index]))
			return false;
	return token(cursor, "]");
}

int aux_install_slot_manifest_decode(const void *json, size_t length,
	struct aux_install_slot_manifest *manifest)
{
	struct aux_cursor cursor = {json, length};
	struct aux_install_slot_manifest decoded = {0};
	struct aux_install_bytes key, value;
	uint64_t version = 0;
	unsigned seen = 0;

	if (!json || !manifest)
		return AUX_INSTALL_E_ARGUMENT;
	if (length > AUX_INSTALL_MANIFEST_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (!aux_utf8(json, length) || !token(&cursor, "{"))
		return AUX_INSTALL_E_FORMAT;
	do {
		if (!json_string(&cursor, &key) || !token(&cursor, ":"))
			return AUX_INSTALL_E_FORMAT;
		if (text_is(key, "version")) {
			if ((seen & 1U) || !json_uint(&cursor, &version) ||
				version != AUX_INSTALL_SLOT_MANIFEST_VERSION)
				return AUX_INSTALL_E_FORMAT;
			seen |= 1U;
		} else if (text_is(key, "install_id")) {
			if ((seen & 2U) || !json_string(&cursor, &value) ||
				!aux_uuid(value, decoded.install_id))
				return AUX_INSTALL_E_FORMAT;
			seen |= 2U;
		} else if (text_is(key, "partitions")) {
			if ((seen & 4U) || !slot_manifest_partitions(&cursor, &decoded))
				return AUX_INSTALL_E_FORMAT;
			seen |= 4U;
		} else {
			return AUX_INSTALL_E_FORMAT;
		}
	} while (token(&cursor, ","));
	if (!token(&cursor, "}") || seen != 7U)
		return AUX_INSTALL_E_FORMAT;
	spaces(&cursor);
	if (cursor.size)
		return AUX_INSTALL_E_FORMAT;
	decoded.version = (uint32_t)version;
	*manifest = decoded;
	return AUX_INSTALL_OK;
}

int aux_install_status_query_parse(const void *json, size_t length,
	struct aux_install_status_query *query)
{
	struct aux_cursor cursor = {json, length};
	struct aux_install_bytes key, value, id = {0};
	unsigned seen = 0;
	uint8_t uuid[AUX_INSTALL_UUID_SIZE];
	uint64_t version;

	if (!query)
		return AUX_INSTALL_E_ARGUMENT;
	*query = (struct aux_install_status_query){0};
	if (!json)
		return AUX_INSTALL_E_ARGUMENT;
	if (length > AUX_INSTALL_STATUS_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (!aux_utf8(json, length) || !token(&cursor, "{"))
		return AUX_INSTALL_E_FORMAT;
	do {
		if (!json_string(&cursor, &key) || !token(&cursor, ":"))
			return AUX_INSTALL_E_FORMAT;
		if (text_is(key, "v")) {
			if ((seen & 1) || !json_uint(&cursor, &version) || version != AUX_INSTALL_STATUS_PROTOCOL)
				return AUX_INSTALL_E_FORMAT;
			seen |= 1;
		} else if (text_is(key, "op")) {
			if ((seen & 2) || !json_string(&cursor, &value) || !text_is(value, "status"))
				return AUX_INSTALL_E_FORMAT;
			seen |= 2;
		} else if (text_is(key, "install_id")) {
			if ((seen & 4) || !json_string(&cursor, &id) || !aux_uuid(id, uuid))
				return AUX_INSTALL_E_FORMAT;
			seen |= 4;
		} else if (!skip_json(&cursor, 16)) {
			return AUX_INSTALL_E_FORMAT;
		}
	} while (token(&cursor, ","));
	if (seen != 7 || !token(&cursor, "}"))
		return AUX_INSTALL_E_FORMAT;
	spaces(&cursor);
	if (cursor.size)
		return AUX_INSTALL_E_FORMAT;
	query->install_id = (const char *)id.data;
	query->install_id_length = id.size;
	return AUX_INSTALL_OK;
}
