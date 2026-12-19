/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_MANIFEST_H
#define AUXINSTALL_MANIFEST_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <auxinstall/errors.h>

#define AUX_INSTALL_MANIFEST_MAGIC "AUXINSTALL1\n"
#define AUX_INSTALL_MANIFEST_MAX (256U * 1024U)
#define AUX_INSTALL_ARTIFACT_MAX 128U
#define AUX_INSTALL_NAME_MAX 255U
#define AUX_INSTALL_RELEASE_MAX 128U
#define AUX_INSTALL_UUID_SIZE 16U
#define AUX_INSTALL_KEY_ID_SIZE 8U
#define AUX_INSTALL_PUBLIC_KEY_SIZE 32U
#define AUX_INSTALL_SIGNATURE_SIZE 64U
#define AUX_INSTALL_MANIFEST_ENVELOPE_MAX (AUX_INSTALL_MANIFEST_MAX + \
	AUX_INSTALL_SIGNATURE_SIZE + 64U)
#define AUX_INSTALL_SHA256_SIZE 32U
#define AUX_INSTALL_WRAPPED_CEK_SIZE 60U
#define AUX_INSTALL_VERSION_FLOOR_PATH "/auxos_meta/auxinstall/version-floor"
#define AUX_INSTALL_VERSION_FLOOR_MAGIC "AUXFLOOR"
#define AUX_INSTALL_VERSION_FLOOR_SIZE 48U

struct aux_install_bytes {
	const uint8_t *data;
	size_t size;
};

/* Return an aux_install_error and copy the trusted raw Ed25519 key on success. */
typedef int (*aux_install_key_lookup)(void *context,
	const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE]);

enum aux_install_artifact_role {
	/* Reserved ABI value; the manifest parser does not accept ram-image. */
	AUX_INSTALL_ROLE_RAM_IMAGE = 1,
	AUX_INSTALL_ROLE_BOOT_IMAGE,
	AUX_INSTALL_ROLE_MODULE,
	AUX_INSTALL_ROLE_DRIVER_PACK,
	AUX_INSTALL_ROLE_PARTITION_IMAGE,
	AUX_INSTALL_ROLE_WINDOWS_IMAGE,
	AUX_INSTALL_ROLE_LOCAL_FILE,
	AUX_INSTALL_ROLE_HASH_TREE,
};

enum aux_install_artifact_encoding {
	AUX_INSTALL_PLAIN = 1,
	AUX_INSTALL_CHUNKED,
	AUX_INSTALL_SEALED,
};

enum aux_install_userdata_mode {
	AUX_INSTALL_USERDATA_KEEP = 1,
	AUX_INSTALL_USERDATA_WIPE,
	AUX_INSTALL_USERDATA_SHRINK,
};

enum aux_install_default_boot {
	AUX_INSTALL_BOOT_AUXILIARYOS = 1,
	AUX_INSTALL_BOOT_ANDROID,
};

struct aux_install_plan {
	uint64_t windows_target_bytes;
	enum aux_install_userdata_mode userdata_mode;
	enum aux_install_default_boot default_boot;
};

struct aux_install_hashtree_ref {
	struct aux_install_bytes name;
	uint32_t leaf_size;
	uint8_t root[AUX_INSTALL_SHA256_SIZE];
};

struct aux_install_artifact {
	uint8_t artifact_id[AUX_INSTALL_UUID_SIZE];
	enum aux_install_artifact_role role;
	struct aux_install_bytes name;
	enum aux_install_artifact_encoding encoding;
	uint64_t plain_size;
	uint64_t cipher_size;
	uint8_t cipher_sha256[AUX_INSTALL_SHA256_SIZE];
	uint8_t wrapped_cek[AUX_INSTALL_WRAPPED_CEK_SIZE];
	struct aux_install_bytes target_partition;
	uint8_t image_sha256[AUX_INSTALL_SHA256_SIZE];
	uint64_t partition_bytes;
	uint8_t partition_sha256[AUX_INSTALL_SHA256_SIZE];
	struct aux_install_bytes plain_chunk_hashes;
	uint32_t plain_chunk_count;
	struct aux_install_hashtree_ref hashtree;
};

struct aux_install_manifest {
	uint8_t key_id[AUX_INSTALL_KEY_ID_SIZE];
	uint64_t version;
	uint8_t install_id[AUX_INSTALL_UUID_SIZE];
	struct aux_install_bytes release_id;
	struct aux_install_plan plan;
	struct aux_install_bytes artifacts;
	size_t artifact_count;
};

struct aux_install_manifest_resume {
	uint8_t install_id[AUX_INSTALL_UUID_SIZE];
	uint64_t version;
};

/* Reject a name offset that cannot be represented in the parser index. */
bool aux_install_name_offset_u32(size_t offset, uint32_t *result);

/* New installs require version > floor. Views borrow the immutable envelope. */
int aux_install_manifest_verify(const void *envelope, size_t size, uint64_t floor,
	aux_install_key_lookup lookup, void *context, struct aux_install_manifest *result);
/* The caller supplies a validated journal record and checks the envelope hash. */
int aux_install_manifest_verify_resume(const void *envelope, size_t size, uint64_t floor,
	const struct aux_install_manifest_resume *resume, aux_install_key_lookup lookup,
	void *context, struct aux_install_manifest *result);
int aux_install_version_floor_decode(const void *record, size_t size, uint64_t *floor);
void aux_install_version_floor_encode(uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE], uint64_t floor);
int aux_install_manifest_artifact(const struct aux_install_manifest *manifest,
	size_t index, struct aux_install_artifact *artifact);
int aux_install_artifact_plain_hash(const struct aux_install_artifact *artifact,
	uint32_t index, uint8_t hash[AUX_INSTALL_SHA256_SIZE]);

#endif
