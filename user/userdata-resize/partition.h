/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERDATA_RESIZE_PARTITION_H
#define USERDATA_RESIZE_PARTITION_H

#include <stddef.h>
#include <stdint.h>

struct partmgr_manager;

struct resize_partition {
	uint8_t disk_guid[16], guid[16];
	uint64_t start_sector, sectors;
	uint32_t sector_size, crc[3], target_crc[3];
};

/* Load both copies through partmgr. For a new transaction, compute and
 * validate the expected tail-only edit without writing either table.
 */
int resize_partition_read(struct partmgr_manager *mgr,int fd,size_t index,
	uint64_t target_sectors,struct resize_partition *partition);
int resize_partition_commit(struct partmgr_manager *mgr);

#endif
