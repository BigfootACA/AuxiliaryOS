/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_AUX_BLOCK_H
#define AUXILIARYOS_AUX_BLOCK_H

#include<stdint.h>
#include<sys/ioctl.h>

/* Stable block identity returned by an opened device node. GUID bytes use the
 * mixed-endian representation stored in a GPT header/entry. */
typedef struct aux_block_identity{
	uint64_t diskseq;
	uint64_t capacity_bytes;
	uint64_t start_lba;
	uint64_t size_lba;
	uint32_t partition_number;
	uint32_t logical_block_bytes;
	uint8_t disk_guid[16];
	uint8_t partition_guid[16];
	uint8_t gpt;
	uint8_t reserved[7];
}aux_block_identity;

typedef struct aux_block_range{
	uint64_t start;
	uint64_t count;
}aux_block_range;

/* Transport of this opened whole device, never inferred from its node name. */
typedef struct aux_block_media {
	uint32_t ufs_device_crc;
	uint32_t ufs_unit_crc;
	uint8_t writable_ufs;
	uint8_t virtio;
	uint8_t lun;
	uint8_t ufs;
	uint8_t reserved[4];
} aux_block_media;

#define AUX_BLKGETDISKSEQ _IOR(0x12, 0x80, uint64_t)
#define AUX_BLKGETIDENTITY _IOR(0x12,0x81,aux_block_identity)
#define AUX_BLKCLAIM_RANGE _IOW(0x12,0x82,aux_block_range)
#define AUX_BLKRELEASE_RANGE _IOW(0x12,0x83,aux_block_range)
#define AUX_BLKDOWNGRADE_RANGE _IOW(0x12,0x84,aux_block_range)
#define AUX_BLKUPGRADE_RANGE _IOW(0x12,0x85,aux_block_range)
#define AUX_BLKGETMEDIA _IOR(0x12, 0x87, aux_block_media)

#endif
