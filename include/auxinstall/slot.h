/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SLOT_H
#define AUXINSTALL_SLOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUX_SLOT_COUNT 2U
#define AUX_SLOT_NAME_MAX 64U
#define AUX_SLOT_JOURNAL_MAGIC "AUXSLOT1"
#define AUX_SLOT_JOURNAL_VERSION 1U
#define AUX_SLOT_JOURNAL_SIZE 64U
#define AUX_SLOT_JOURNAL_COPIES 2U
#define AUX_SLOT_JOURNAL_OLD_LUN_MASK 0x000000ffU
#define AUX_SLOT_JOURNAL_TARGET_LUN_MASK 0x0000ff00U
#define AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT 8U
#define AUX_SLOT_JOURNAL_TAG_MASK 0xffff0000U
#define AUX_SLOT_JOURNAL_TAG_SHIFT 16U
#define AUX_SLOT_INSTALL_ID_SIZE 16U
#define AUX_SLOT_SHA256_SIZE 32U
#define AUX_SLOT_ACTIVATION_MAGIC "AUXACT1"
#define AUX_SLOT_ACTIVATION_VERSION 1U
#define AUX_SLOT_ACTIVATION_SIZE 96U

#define AUX_SLOT_PRIORITY_SHIFT 48U
#define AUX_SLOT_PRIORITY_MASK (UINT64_C(3) << AUX_SLOT_PRIORITY_SHIFT)
#define AUX_SLOT_ACTIVE_BIT (UINT64_C(1) << 50)
#define AUX_SLOT_RETRY_SHIFT 51U
#define AUX_SLOT_RETRY_MASK (UINT64_C(7) << AUX_SLOT_RETRY_SHIFT)
#define AUX_SLOT_SUCCESSFUL_BIT (UINT64_C(1) << 54)
#define AUX_SLOT_UNBOOTABLE_BIT (UINT64_C(1) << 55)
#define AUX_SLOT_MANAGED_MASK (AUX_SLOT_PRIORITY_MASK | AUX_SLOT_ACTIVE_BIT | \
	AUX_SLOT_RETRY_MASK | AUX_SLOT_SUCCESSFUL_BIT | AUX_SLOT_UNBOOTABLE_BIT)

enum aux_slot_system {
	AUX_SLOT_ANDROID = 0,
	AUX_SLOT_AUXILIARY = 1,
};

enum aux_slot_stage {
	AUX_SLOT_STAGE_NONE = 0,
	AUX_SLOT_STAGE_DRY_RUN,
	AUX_SLOT_STAGE_JOURNAL,
	AUX_SLOT_STAGE_TARGET_PREPARE,
	AUX_SLOT_STAGE_FIRMWARE_COPY,
	AUX_SLOT_STAGE_FIRMWARE_VERIFY,
	AUX_SLOT_STAGE_GPT_COMMIT,
	AUX_SLOT_STAGE_GPT_VERIFY,
	AUX_SLOT_STAGE_BOOT_LUN_WRITE,
	AUX_SLOT_STAGE_BOOT_LUN_VERIFY,
	AUX_SLOT_STAGE_COMPLETE,
	AUX_SLOT_STAGE_RECOVERY,
};

struct aux_slot_attributes {
	uint64_t raw;
	unsigned priority;
	unsigned retry;
	bool active;
	bool successful;
	bool unbootable;
};

struct aux_slot_pair {
	struct aux_slot_attributes slot[AUX_SLOT_COUNT];
	unsigned active_slot;
};

/* This is the on-media record. The CRC covers bytes 0 through 59. */
struct __attribute__((packed)) aux_slot_journal_record {
	uint8_t magic[8];
	uint16_t version;
	uint16_t size;
	uint64_t generation;
	uint8_t source_slot;
	uint8_t target_slot;
	uint8_t stage;
	uint8_t firmware_index;
	uint32_t flags;
	uint64_t old_attributes[AUX_SLOT_COUNT];
	uint64_t new_attributes[AUX_SLOT_COUNT];
	uint32_t crc32c;
};

_Static_assert(sizeof(struct aux_slot_journal_record) == AUX_SLOT_JOURNAL_SIZE,
	"AUXSLOT1 journal record must be 64 bytes");

enum aux_slot_activation_state {
	AUX_SLOT_ACTIVATION_PENDING = 1,
	AUX_SLOT_ACTIVATION_COMPLETE,
};

struct aux_slot_activation_record {
	uint8_t magic[8];
	uint16_t version;
	uint16_t size;
	uint8_t target_slot;
	uint8_t state;
	uint8_t reserved[2];
	uint64_t generation;
	uint8_t install_id[AUX_SLOT_INSTALL_ID_SIZE];
	uint8_t manifest_sha256[AUX_SLOT_SHA256_SIZE];
	uint8_t padding[20];
	uint32_t crc32c;
};

_Static_assert(sizeof(struct aux_slot_activation_record) ==
	AUX_SLOT_ACTIVATION_SIZE,
	"AUXACT1 activation record must be 96 bytes");

enum aux_slot_firmware_class {
	AUX_SLOT_FIRMWARE_ALLOW = 0,
	AUX_SLOT_FIRMWARE_EXCLUDED,
	AUX_SLOT_FIRMWARE_DENY,
};

struct aux_slot_transaction_ops {
	void *opaque;
	int (*journal_write)(void *opaque,
		const struct aux_slot_journal_record *record);
	int (*journal_read)(void *opaque,
		struct aux_slot_journal_record *record);
	/* When present, sync_firmware handles one allowlisted item per call. */
	unsigned (*firmware_count)(void *opaque);
	int (*sync_firmware)(void *opaque, unsigned source_slot,
		unsigned target_slot, unsigned start_index, bool dry_run,
		unsigned *completed_index);
	int (*gpt_read)(void *opaque, uint64_t attributes[AUX_SLOT_COUNT]);
	int (*gpt_write)(void *opaque,
		const uint64_t attributes[AUX_SLOT_COUNT]);
	int (*gpt_readback)(void *opaque,
		uint64_t attributes[AUX_SLOT_COUNT]);
	int (*boot_lun_read)(void *opaque, uint8_t *value);
	int (*boot_lun_write)(void *opaque, uint8_t value);
	int (*activation_read)(void *opaque,
			       struct aux_slot_activation_record *record);
	int (*activation_write)(void *opaque,
				const struct aux_slot_activation_record *record);
};

struct aux_slot_transaction {
	uint64_t old_attributes[AUX_SLOT_COUNT];
	uint64_t new_attributes[AUX_SLOT_COUNT];
	uint8_t old_boot_lun;
	uint8_t target_boot_lun;
	unsigned source_slot;
	unsigned target_slot;
	unsigned firmware_index;
	uint64_t generation;
};

struct aux_slot_activate_partition {
	const char *name;
	size_t name_length;
	uint64_t image_bytes;
	uint8_t image_sha256[AUX_SLOT_SHA256_SIZE];
	uint64_t partition_bytes;
	uint8_t partition_sha256[AUX_SLOT_SHA256_SIZE];
};

struct aux_slot_activate_req {
	char target_slot;
	uint8_t install_id[AUX_SLOT_INSTALL_ID_SIZE];
	uint8_t manifest_sha256[AUX_SLOT_SHA256_SIZE];
	const struct aux_slot_activate_partition *partitions;
	size_t partition_count;
	/* The production caller supplies the device path; tests may inject ops. */
	const char *device_path;
	const struct aux_slot_transaction_ops *operations;
};

struct aux_slot_activate_result {
	bool already_done;
	enum aux_slot_stage stage;
};

int aux_slot_decode_attributes(uint64_t raw,
	struct aux_slot_attributes *decoded);
uint64_t aux_slot_set_attributes(uint64_t old, unsigned priority,
	bool active, unsigned retry, bool successful, bool unbootable);
uint64_t aux_slot_default_attributes(uint64_t old, bool active);
uint64_t aux_slot_one_shot_attributes(uint64_t old, bool active,
	bool target);
/* The target stays inactive and unbootable until its contents verify. */
uint64_t aux_slot_new_write_attributes(uint64_t old, bool active);
uint64_t aux_slot_verified_write_attributes(uint64_t old, bool active,
	bool default_slot);
int aux_slot_validate_pair(const uint64_t attributes[AUX_SLOT_COUNT],
	unsigned active_slot);
int aux_slot_validate_activation_pair(
	const uint64_t attributes[AUX_SLOT_COUNT], unsigned active_slot);
int aux_slot_plan_reboot_other(const uint64_t current[AUX_SLOT_COUNT],
	unsigned source_slot, uint8_t old_boot_lun,
	struct aux_slot_transaction *transaction);
int aux_slot_plan_new_install(const uint64_t current[AUX_SLOT_COUNT],
	unsigned source_slot, unsigned target_slot, bool make_default,
	uint64_t staged[AUX_SLOT_COUNT], uint64_t verified[AUX_SLOT_COUNT]);
int aux_slot_plan_verified_activation(
	const uint64_t current[AUX_SLOT_COUNT], unsigned source_slot,
	unsigned target_slot, uint8_t old_boot_lun,
	struct aux_slot_transaction *transaction);
int aux_slot_plan_boot_failure(
	const uint64_t current[AUX_SLOT_COUNT], unsigned active_slot,
	uint64_t next[AUX_SLOT_COUNT], unsigned *fallback_slot);

enum aux_slot_firmware_class aux_slot_firmware_classify(const char *name);
int aux_slot_firmware_name(const char *base, unsigned slot,
	char output[AUX_SLOT_NAME_MAX]);
size_t aux_slot_firmware_count(void);
const char *aux_slot_firmware_base(size_t index);

uint32_t aux_slot_crc32c(const void *data, size_t length);
void aux_slot_journal_seal(struct aux_slot_journal_record *record);
bool aux_slot_journal_valid(const struct aux_slot_journal_record *record);
int aux_slot_journal_choose(
	const struct aux_slot_journal_record copies[AUX_SLOT_JOURNAL_COPIES],
	struct aux_slot_journal_record *chosen);
int aux_slot_transaction_run(struct aux_slot_transaction *transaction,
	const struct aux_slot_transaction_ops *ops, bool dry_run);
int aux_slot_transaction_resume(struct aux_slot_transaction *transaction,
	const struct aux_slot_journal_record *record,
	const struct aux_slot_transaction_ops *ops);
void aux_slot_activation_seal(struct aux_slot_activation_record *record);
bool aux_slot_activation_valid(const struct aux_slot_activation_record *record);
int aux_slot_activate_verified(const struct aux_slot_activate_req *req,
			       struct aux_slot_activate_result *out);

#endif
