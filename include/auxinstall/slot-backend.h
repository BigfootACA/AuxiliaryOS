/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXINSTALL_SLOT_BACKEND_H
#define AUXINSTALL_SLOT_BACKEND_H

#include <auxinstall/slot.h>
#include <stdbool.h>
#include <stdint.h>

struct gpt;

#define AUX_SLOT_FIRMWARE_RECORD_MAGIC "AUXFW1"
#define AUX_SLOT_FIRMWARE_RECORD_VERSION 1U
#define AUX_SLOT_FIRMWARE_RECORD_SIZE 256U
#define AUX_SLOT_FIRMWARE_RECORD_OFFSET \
	(AUX_SLOT_JOURNAL_COPIES * AUX_SLOT_JOURNAL_SIZE)
#define AUX_SLOT_FIRMWARE_MAX 32U
#define AUX_SLOT_ACTIVATION_RECORD_OFFSET \
	(AUX_SLOT_FIRMWARE_RECORD_OFFSET + \
	 AUX_SLOT_FIRMWARE_MAX * AUX_SLOT_FIRMWARE_RECORD_SIZE)

struct __attribute__((packed)) aux_slot_firmware_record {
	uint8_t magic[8];
	uint16_t version;
	uint16_t size;
	uint8_t index;
	uint8_t source_slot;
	uint8_t target_slot;
	uint8_t state;
	uint8_t source_type[16];
	uint8_t source_guid[16];
	uint8_t target_type[16];
	uint8_t target_guid[16];
	uint64_t source_first_lba;
	uint64_t source_last_lba;
	uint64_t target_first_lba;
	uint64_t target_last_lba;
	uint8_t source_sha256[32];
	uint8_t target_before_sha256[32];
	uint8_t target_after_sha256[32];
	uint8_t reserved[44];
	uint32_t crc32c;
};

_Static_assert(sizeof(struct aux_slot_firmware_record) ==
	AUX_SLOT_FIRMWARE_RECORD_SIZE,
	"AUXFW1 firmware identity record must be 256 bytes");

void aux_slot_firmware_record_seal(struct aux_slot_firmware_record *record);
bool aux_slot_firmware_record_valid(
	const struct aux_slot_firmware_record *record);

struct aux_slot_backend {
	int fd;
	int journal_fd;
	int bus;
	uint64_t block_instance;
	unsigned sector_size;
	char block_name[64];
	char block_path[128];
	struct gpt *table;
	size_t entry_index[AUX_SLOT_COUNT];
	struct aux_slot_firmware_record firmware[AUX_SLOT_FIRMWARE_MAX];
	bool firmware_valid[AUX_SLOT_FIRMWARE_MAX];
};

/* fd remains owned by the caller and must be serialized for this backend. */
int aux_slot_backend_init(struct aux_slot_backend *backend, int fd, int bus,
	uint64_t block_instance, int journal_fd, const char *block_name);
void aux_slot_backend_close(struct aux_slot_backend *backend);
int aux_slot_backend_read_journal(struct aux_slot_backend *backend,
	struct aux_slot_journal_record *record);
int aux_slot_backend_activation_read(struct aux_slot_backend *backend,
				     struct aux_slot_activation_record *record);
int aux_slot_backend_activation_write(struct aux_slot_backend *backend,
				      const struct aux_slot_activation_record *record);
int aux_slot_backend_read_boot_lun(struct aux_slot_backend *backend,
	uint8_t *value);
struct aux_slot_transaction_ops aux_slot_backend_operations(
	struct aux_slot_backend *backend);
int aux_slot_backend_verify_partitions(struct aux_slot_backend *backend,
				       const struct aux_slot_activate_partition *partitions,
	size_t partition_count, unsigned int target_slot);

#endif
