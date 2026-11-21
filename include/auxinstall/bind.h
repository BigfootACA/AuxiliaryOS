/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_BIND_H
#define AUXINSTALL_BIND_H

#include <auxinstall/manifest.h>
#include <stdbool.h>

#define AUX_INSTALL_BIND_MAGIC "AUXBIND1"
#define AUX_INSTALL_BIND_VERSION 1U
#define AUX_INSTALL_BIND_MAX 592U
#define AUX_INSTALL_SERIAL_MAX 255U
#define AUX_INSTALL_BIND_PERSISTENT_EXPIRES UINT64_MAX
#define AUX_INSTALL_BIND_RTC_MIN UINT64_C(1577836800)
#define AUX_INSTALL_BIND_PATH "/auxinstall/AUXBIND1"
#define AUX_INSTALL_STAGE2_PATH "/auxinstall/stage2.sealed"
#define AUX_INSTALL_BIND_META_PATH "/auxos_meta/auxinstall/rollback-index"
#define AUX_INSTALL_REPORT_KEY_PATH "/etc/auxinstall/report.key"
#define AUX_INSTALL_REPORT_KEY_SIZE 32U

enum aux_install_bind_field {
	AUX_INSTALL_BIND_T_VERSION = 1,
	AUX_INSTALL_BIND_T_KEY_ID,
	AUX_INSTALL_BIND_T_BOARD_SERIAL,
	AUX_INSTALL_BIND_T_INSTALL_ID,
	AUX_INSTALL_BIND_T_RELEASE_ID,
	AUX_INSTALL_BIND_T_EXPIRES,
	AUX_INSTALL_BIND_T_STAGE2_SHA256,
	AUX_INSTALL_BIND_T_IMAGE_KIND,
	AUX_INSTALL_BIND_T_STAGE2_ARTIFACT_ID,
	AUX_INSTALL_BIND_T_ROLLBACK_INDEX,
};

enum aux_install_image_kind {
	AUX_INSTALL_IMAGE_RAM_INSTALLER = 1,
	AUX_INSTALL_IMAGE_PERSISTENT,
};

struct aux_install_bind {
	uint8_t key_id[AUX_INSTALL_KEY_ID_SIZE];
	struct aux_install_bytes board_serial;
	uint8_t install_id[AUX_INSTALL_UUID_SIZE];
	struct aux_install_bytes release_id;
	uint64_t expires;
	uint8_t stage2_sha256[AUX_INSTALL_SHA256_SIZE];
	enum aux_install_image_kind image_kind;
	uint8_t stage2_artifact_id[AUX_INSTALL_UUID_SIZE];
	uint64_t rollback_index;
};

enum aux_install_bind_floor_state {
	AUX_INSTALL_BIND_FLOOR_ERROR = -1,
	AUX_INSTALL_BIND_FLOOR_ABSENT,
	AUX_INSTALL_BIND_FLOOR_VALID,
};

struct aux_install_bind_floor {
	enum aux_install_bind_floor_state auxos_meta_state;
	uint64_t auxos_meta_index;
	enum aux_install_bind_floor_state slot_manifest_state;
	uint64_t slot_manifest_install_id_index;
};

/*
 * now is RTC Unix seconds, or zero without a valid RTC. It is ignored for
 * persistent records. The result borrows the signed record.
 */
int aux_install_bind_verify(const void *record, size_t size,
	const void *expected_serial, size_t serial_size, uint64_t now,
	const struct aux_install_bind_floor *floor,
	aux_install_key_lookup lookup, void *context, struct aux_install_bind *result);

#endif
