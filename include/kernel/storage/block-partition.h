/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_STORAGE_BLOCK_PARTITION_H
#define KERNEL_STORAGE_BLOCK_PARTITION_H

#include<stdint.h>

typedef enum blk_partition_scheme{
	BLK_PARTITION_NONE,
	BLK_PARTITION_MBR,
	BLK_PARTITION_GPT,
	BLK_PARTITION_ELTORITO,
}blk_partition_scheme;

/* GUID byte arrays retain the on-disk GPT mixed-endian representation. */
typedef struct blk_partition_info{
	blk_partition_scheme scheme;
	uint32_t number;
	/* Native logical block units, relative to the whole parent disk. */
	uint64_t start_lba;
	uint64_t size_lba;
	uint32_t mbr_disk_signature;
	uint8_t mbr_type;
	uint8_t mbr_entry[16];
	uint8_t disk_guid[16];
	uint8_t type_guid[16];
	uint8_t unique_guid[16];
	uint64_t gpt_attributes;
	/* Preserve the standard GPT entry, including its original UTF-16 name. */
	uint8_t gpt_entry[128];
	uint32_t boot_entry;
	uint8_t boot_platform;
	/* Parent-relative logical-block ranges are retained for range claims. */
	uint32_t parent_partition;
	uint32_t mbr_relative_number;
}blk_partition_info;

typedef enum blk_boot_signature{
	BLK_BOOT_SIGNATURE_NONE,
	BLK_BOOT_SIGNATURE_MBR,
	BLK_BOOT_SIGNATURE_GUID,
}blk_boot_signature;

/* Firmware description of the partition the running image was loaded from. */
typedef struct blk_boot_partition{
	uint64_t start_lba;
	uint64_t size_lba;
	uint32_t boot_entry;
	uint8_t scheme;
	uint8_t signature_type;
	uint8_t reserved[2];
	uint8_t signature[16];
}blk_boot_partition;

#define BLK_BOOT_PARTITION_PROP "auxiliaryos,boot-partition"

#endif
