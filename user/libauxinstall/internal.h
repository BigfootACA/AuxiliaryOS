/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_INTERNAL_H
#define AUXINSTALL_INTERNAL_H

#include <auxinstall/manifest.h>
#include <stdbool.h>

struct aux_cursor {
	const uint8_t *data;
	size_t size;
};

struct aux_install_bytes aux_take(struct aux_cursor *cursor, size_t size);
bool aux_literal(struct aux_cursor *cursor, const char *literal);
bool aux_decimal(struct aux_cursor *cursor, uint64_t *value);
bool aux_hex(struct aux_install_bytes text, uint8_t *out, size_t size);
bool aux_uuid(struct aux_install_bytes text, uint8_t out[AUX_INSTALL_UUID_SIZE]);
bool aux_name(struct aux_install_bytes name, size_t max);
bool aux_utf8(const uint8_t *text, size_t size);
bool aux_install_name_offset_u32(size_t offset, uint32_t *result);
uint64_t aux_load_be(const uint8_t *data, size_t size);
void aux_store_be(uint8_t *data, size_t size, uint64_t value);
int aux_signature(const uint8_t id[AUX_INSTALL_KEY_ID_SIZE], const uint8_t *data,
	size_t length, aux_install_key_lookup lookup, void *context);

#endif
