// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/bind.h>
#include <string.h>

static struct aux_install_bytes tlv(struct aux_cursor *cursor, enum aux_install_bind_field field)
{
	struct aux_install_bytes header = aux_take(cursor, 4);

	if (!header.data || aux_load_be(header.data, 2) != (unsigned)field)
		return (struct aux_install_bytes){0};
	return aux_take(cursor, (size_t)aux_load_be(header.data + 2, 2));
}

static bool tlv_copy(struct aux_cursor *cursor, enum aux_install_bind_field field,
	uint8_t *out, size_t size)
{
	struct aux_install_bytes value = tlv(cursor, field);

	if (value.size != size)
		return false;
	memcpy(out, value.data, size);
	return true;
}

int aux_install_bind_verify(const void *record, size_t size, const void *expected_serial,
	size_t serial_size, uint64_t now, const struct aux_install_bind_floor *floor,
	aux_install_key_lookup lookup, void *context, struct aux_install_bind *result)
{
	struct aux_install_bind binding = {0};
	struct aux_install_bytes field;
	struct aux_cursor cursor;
	uint64_t floor_index = 0;
	bool have_floor = false;
	int error;

	if (!result)
		return AUX_INSTALL_E_ARGUMENT;
	*result = binding;
	if (!record || !expected_serial || !serial_size || !floor || !lookup)
		return AUX_INSTALL_E_ARGUMENT;
	if (size > AUX_INSTALL_BIND_MAX || serial_size > AUX_INSTALL_SERIAL_MAX)
		return AUX_INSTALL_E_LIMIT;
	if (size <= AUX_INSTALL_SIGNATURE_SIZE)
		return AUX_INSTALL_E_FORMAT;
	cursor = (struct aux_cursor){record, size - AUX_INSTALL_SIGNATURE_SIZE};
	if (!aux_literal(&cursor, AUX_INSTALL_BIND_MAGIC))
		return AUX_INSTALL_E_FORMAT;
	field = tlv(&cursor, AUX_INSTALL_BIND_T_VERSION);
	if (field.size != 2 || aux_load_be(field.data, 2) != AUX_INSTALL_BIND_VERSION ||
	    !tlv_copy(&cursor, AUX_INSTALL_BIND_T_KEY_ID, binding.key_id, sizeof(binding.key_id)))
		return AUX_INSTALL_E_FORMAT;
	binding.board_serial = tlv(&cursor, AUX_INSTALL_BIND_T_BOARD_SERIAL);
	if (!binding.board_serial.size || binding.board_serial.size > AUX_INSTALL_SERIAL_MAX ||
	    !aux_utf8(binding.board_serial.data, binding.board_serial.size) ||
	    !tlv_copy(&cursor, AUX_INSTALL_BIND_T_INSTALL_ID, binding.install_id, sizeof(binding.install_id)))
		return AUX_INSTALL_E_FORMAT;
	binding.release_id = tlv(&cursor, AUX_INSTALL_BIND_T_RELEASE_ID);
	if (!aux_name(binding.release_id, AUX_INSTALL_RELEASE_MAX))
		return AUX_INSTALL_E_FORMAT;
	field = tlv(&cursor, AUX_INSTALL_BIND_T_EXPIRES);
	if (field.size != 8)
		return AUX_INSTALL_E_FORMAT;
	binding.expires = aux_load_be(field.data, field.size);
	if (!tlv_copy(&cursor, AUX_INSTALL_BIND_T_STAGE2_SHA256, binding.stage2_sha256,
		      sizeof(binding.stage2_sha256)))
		return AUX_INSTALL_E_FORMAT;
	field = tlv(&cursor, AUX_INSTALL_BIND_T_IMAGE_KIND);
	if (field.size != 1 || (field.data[0] != AUX_INSTALL_IMAGE_RAM_INSTALLER &&
				field.data[0] != AUX_INSTALL_IMAGE_PERSISTENT))
		return AUX_INSTALL_E_FORMAT;
	binding.image_kind = field.data[0];
	if (!tlv_copy(&cursor, AUX_INSTALL_BIND_T_STAGE2_ARTIFACT_ID, binding.stage2_artifact_id,
		      sizeof(binding.stage2_artifact_id)))
		return AUX_INSTALL_E_FORMAT;
	field = tlv(&cursor, AUX_INSTALL_BIND_T_ROLLBACK_INDEX);
	if (field.size != sizeof(binding.rollback_index))
		return AUX_INSTALL_E_FORMAT;
	binding.rollback_index = aux_load_be(field.data, field.size);
	if (cursor.size)
		return AUX_INSTALL_E_FORMAT;
	error = aux_signature(binding.key_id, record, size - AUX_INSTALL_SIGNATURE_SIZE, lookup, context);
	if (error)
		return error;
	if (binding.board_serial.size != serial_size ||
	    memcmp(binding.board_serial.data, expected_serial, serial_size))
		return AUX_INSTALL_E_BINDING;
	if (binding.image_kind == AUX_INSTALL_IMAGE_PERSISTENT) {
		if (floor->auxos_meta_state == AUX_INSTALL_BIND_FLOOR_ERROR ||
		    floor->slot_manifest_state == AUX_INSTALL_BIND_FLOOR_ERROR ||
		    (floor->auxos_meta_state != AUX_INSTALL_BIND_FLOOR_ABSENT &&
		     floor->auxos_meta_state != AUX_INSTALL_BIND_FLOOR_VALID) ||
		    (floor->slot_manifest_state != AUX_INSTALL_BIND_FLOOR_ABSENT &&
		     floor->slot_manifest_state != AUX_INSTALL_BIND_FLOOR_VALID))
			return AUX_INSTALL_E_ROLLBACK;
		if (floor->auxos_meta_state == AUX_INSTALL_BIND_FLOOR_VALID) {
			floor_index = floor->auxos_meta_index;
			have_floor = true;
		}
		if (floor->slot_manifest_state == AUX_INSTALL_BIND_FLOOR_VALID) {
			if (!have_floor || floor->slot_manifest_install_id_index > floor_index)
				floor_index = floor->slot_manifest_install_id_index;
			have_floor = true;
		}
		if (!have_floor || !binding.rollback_index || binding.rollback_index < floor_index)
			return AUX_INSTALL_E_ROLLBACK;
		if (binding.expires != AUX_INSTALL_BIND_PERSISTENT_EXPIRES)
			return AUX_INSTALL_E_FORMAT;
	} else {
		if (!binding.rollback_index)
			return AUX_INSTALL_E_ROLLBACK;
		if (binding.expires == AUX_INSTALL_BIND_PERSISTENT_EXPIRES)
			return AUX_INSTALL_E_FORMAT;
		if (now < AUX_INSTALL_BIND_RTC_MIN || now >= binding.expires)
			return AUX_INSTALL_E_EXPIRED;
	}
	*result = binding;
	return AUX_INSTALL_OK;
}
