// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/crypto-params.h>
#include <monocypher-ed25519.h>
#include <string.h>

struct aux_install_bytes aux_take(struct aux_cursor *cursor, size_t size)
{
	if (cursor->size < size)
		return (struct aux_install_bytes){0};
	struct aux_install_bytes result = {cursor->data, size};
	cursor->data += size;
	cursor->size -= size;
	return result;
}

bool aux_literal(struct aux_cursor *cursor, const char *literal)
{
	size_t size = strlen(literal);

	if (cursor->size < size || memcmp(cursor->data, literal, size))
		return false;
	aux_take(cursor, size);
	return true;
}

bool aux_decimal(struct aux_cursor *cursor, uint64_t *value)
{
	size_t size = 0;
	uint64_t number = 0;

	while (size < cursor->size && cursor->data[size] >= '0' && cursor->data[size] <= '9') {
		unsigned digit = cursor->data[size++] - '0';

		if (number > (UINT64_MAX - digit) / 10)
			return false;
		number = number * 10 + digit;
	}
	if (!size || (size > 1 && cursor->data[0] == '0'))
		return false;
	aux_take(cursor, size);
	*value = number;
	return true;
}

static int nibble(uint8_t c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

bool aux_hex(struct aux_install_bytes text, uint8_t *out, size_t size)
{
	if (text.size != size * 2)
		return false;
	for (size_t i = 0; i < size; i++) {
		int high = nibble(text.data[2 * i]), low = nibble(text.data[2 * i + 1]);

		if (high < 0 || low < 0)
			return false;
		out[i] = (uint8_t)(high * 16 + low);
	}
	return true;
}

bool aux_uuid(struct aux_install_bytes text, uint8_t out[AUX_INSTALL_UUID_SIZE])
{
	uint8_t digits[2 * AUX_INSTALL_UUID_SIZE];
	size_t i = 0;

	if (text.size != 36)
		return false;
	for (size_t j = 0; j < text.size; j++) {
		if (j == 8 || j == 13 || j == 18 || j == 23) {
			if (text.data[j] != '-')
				return false;
		} else {
			digits[i++] = text.data[j];
		}
	}
	return aux_hex((struct aux_install_bytes){digits, sizeof(digits)}, out, AUX_INSTALL_UUID_SIZE);
}

bool aux_name(struct aux_install_bytes name, size_t max)
{
	if (!name.size || name.size > max)
		return false;
	for (size_t i = 0; i < name.size; i++) {
		uint8_t c = name.data[i];

		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
			continue;
		if (!i || (c != '.' && c != '_' && c != '-'))
			return false;
	}
	return true;
}

bool aux_utf8(const uint8_t *text, size_t size)
{
	for (size_t i = 0; i < size;) {
		uint8_t lead = text[i++];
		unsigned more;

		if (!lead)
			return false;
		if (lead < 0x80)
			continue;
		if (lead >= 0xc2 && lead <= 0xdf)
			more = 1;
		else if (lead >= 0xe0 && lead <= 0xef)
			more = 2;
		else if (lead >= 0xf0 && lead <= 0xf4)
			more = 3;
		else
			return false;
		if (size - i < more)
			return false;
		if ((lead == 0xe0 && text[i] < 0xa0) || (lead == 0xed && text[i] >= 0xa0) ||
		    (lead == 0xf0 && text[i] < 0x90) || (lead == 0xf4 && text[i] >= 0x90))
			return false;
		for (unsigned j = 0; j < more; j++)
			if ((text[i++] & 0xc0) != 0x80)
				return false;
	}
	return true;
}

bool aux_install_name_offset_u32(size_t offset, uint32_t *result)
{
	if (!result || offset > UINT32_MAX)
		return false;
	*result = (uint32_t)offset;
	return true;
}

uint64_t aux_load_be(const uint8_t *data, size_t size)
{
	uint64_t value = 0;

	while (size--)
		value = (value << 8) | *data++;
	return value;
}

void aux_store_be(uint8_t *data, size_t size, uint64_t value)
{
	while (size) {
		data[--size] = (uint8_t)value;
		value >>= 8;
	}
}

int aux_signature(const uint8_t id[AUX_INSTALL_KEY_ID_SIZE], const uint8_t *data,
	size_t length, aux_install_key_lookup lookup, void *context)
{
	uint8_t key[AUX_INSTALL_PUBLIC_KEY_SIZE] = {0};
	uint8_t hash[AUX_INSTALL_SHA256_SIZE];
	struct aux_install_sha256 sha;
	int error = lookup(context, id, key);

	if (error)
		return error;
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, key, sizeof(key));
	aux_install_sha256_final(&sha, hash);
	if (memcmp(hash, id, AUX_INSTALL_KEY_ID_SIZE))
		return AUX_INSTALL_E_KEY;
	if (crypto_ed25519_check(data + length, key, data, length))
		return AUX_INSTALL_E_SIGNATURE;
	return AUX_INSTALL_OK;
}
