/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_META_H
#define AUXINSTALL_META_H

#include <auxinstall/bind.h>
#include <stddef.h>
#include <stdint.h>

#define AUX_INSTALL_META_PATH "/auxos_meta/auxinstall"
/* The openat API needs the basename while bind.h owns the absolute path. */
#define AUX_INSTALL_META_FLOOR_NAME "version-floor"
#define AUX_INSTALL_META_MANIFEST_NAME "slot-manifest.json"
#define AUX_INSTALL_META_SIGNED_MANIFEST_NAME "AUXINSTALL1.manifest"
#define AUX_INSTALL_META_DEFAULT_BOOT_NAME "default-boot"
#define AUX_INSTALL_META_COMPLETION_NAME "completion"
#define AUX_INSTALL_META_NAME_MAX 64U
#define AUX_INSTALL_META_FLOOR_SIZE AUX_INSTALL_VERSION_FLOOR_SIZE
#define AUX_INSTALL_COMPLETION_MAGIC "AUXCOMP1"
#define AUX_INSTALL_COMPLETION_VERSION 2U
#define AUX_INSTALL_COMPLETION_PHASE_COMMITTED 1U
#define AUX_INSTALL_COMPLETION_SIZE 144U
#define AUX_INSTALL_SLOT_MANIFEST_VERSION 1U
#define AUX_INSTALL_SLOT_PARTITION_COUNT 5U

struct aux_install_slot_manifest_partition {
	uint64_t image_bytes;
	uint8_t image_sha256[AUX_INSTALL_SHA256_SIZE];
	uint64_t partition_bytes;
	uint8_t partition_sha256[AUX_INSTALL_SHA256_SIZE];
};

struct aux_install_slot_manifest {
	uint32_t version;
	uint8_t install_id[AUX_INSTALL_UUID_SIZE];
	struct aux_install_slot_manifest_partition
		partitions[AUX_INSTALL_SLOT_PARTITION_COUNT];
};

/* Shared read-only ABI for stage1 and userspace completion checks. */
struct __attribute__((packed)) aux_install_completion_record {
	uint8_t magic[8];
	uint16_t version;
	uint16_t size;
	uint64_t generation;
	uint8_t slot;
	uint8_t phase;
	uint8_t reserved[2];
	uint64_t manifest_version;
	uint8_t install_id[16];
	/* SHA-256 of the complete signed AUXINSTALL1.manifest file. */
	uint8_t manifest_sha256[32];
	/* SHA-256 of the device-side slot-manifest.json bytes. */
	uint8_t slot_manifest_sha256[32];
	uint8_t record_sha256[32];
};

_Static_assert(sizeof(struct aux_install_completion_record) ==
	AUX_INSTALL_COMPLETION_SIZE,
	"AUXCOMP1 completion record must be 144 bytes");

/* The caller owns dirfd and must keep it open across an atomic update. */
int aux_install_meta_read(int dirfd, const char *name, void *data,
	size_t capacity, size_t *size);
int aux_install_meta_write(int dirfd, const char *name, const void *data,
	size_t size);
int aux_install_meta_read_floor(int dirfd, uint64_t *floor);
int aux_install_meta_check_durable(int dirfd);
int aux_install_meta_is_pristine(int dirfd);
int aux_install_meta_update_floor(int dirfd, uint64_t floor);
/* The implementation is shared with the manifest verifier. */
static inline int aux_install_meta_decode_floor(const void *record,
	size_t size, uint64_t *floor)
{
	return aux_install_version_floor_decode(record, size, floor);
}
int aux_install_completion_decode(const void *data, size_t size,
	struct aux_install_completion_record *record);
void aux_install_completion_encode(struct aux_install_completion_record *record);
int aux_install_meta_read_completion(int dirfd,
	struct aux_install_completion_record *record);
int aux_install_meta_read_default_boot(int dirfd, unsigned *slot);
int aux_install_meta_update_default_boot(int dirfd, unsigned slot);
int aux_install_manifest_digest(const void *data, size_t size,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE]);
int aux_install_slot_manifest_digest(const void *data, size_t size,
	struct aux_install_slot_manifest *manifest,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE]);
int aux_install_meta_commit_success(int dirfd,
	const struct aux_install_completion_record *record,
	const void *manifest, size_t manifest_size,
	const void *slot_manifest, size_t slot_manifest_size,
	unsigned default_slot);
int aux_install_slot_manifest_decode(const void *json, size_t size,
	struct aux_install_slot_manifest *manifest);

#endif
