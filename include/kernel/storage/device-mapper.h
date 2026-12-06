/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device mapper: block devices assembled from a table of targets, each
 * mapping a run of the device's sectors somewhere else, as Linux dm does.
 * Devices are named dm-N and may carry a partition label, so that
 * block:partlabel: lookups find them like any GPT partition.
 */

#ifndef _KERNEL_STORAGE_DEVICE_MAPPER_H
#define _KERNEL_STORAGE_DEVICE_MAPPER_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/storage/block.h>

#define DM_MAJOR 253U
#define DM_DEVICES_MAX 64U

typedef struct dm_target dm_target;
typedef struct dm_target_type dm_target_type;

typedef struct dm_default_key_params{
	uint64_t iv_offset,dun_start;
	uint32_t sector_size;
	bool wrapped_key,skip;
}dm_default_key_params;

struct dm_target_type{
	const char*name;
	/* Move bytes at sector, counted from the start of the target, to or from data. */
	int(*io)(dm_target*target,bio_op op,sector_t sector,void*data,size_t bytes,
		void*holder,bool raw_write_unprotected);
	int(*flush)(dm_target*target);
	/* Drop what the target holds; called once when its device goes away. */
	void(*release)(dm_target*target);
};

/*
 * Positions count 512-byte units, the block layer's addressing unit as in
 * Linux, whatever the hardware block size. A device's logical block size
 * is the largest of its targets' devices (4096 on UFS), and every target
 * boundary must fall on such a block, so I/O reaches 4 KiB devices whole.
 */
struct dm_target{
	sector_t start;
	sector_t length;
	const dm_target_type*type;
	/* linear: the referenced device and the sector the target starts at on it. */
	gendisk*device;
	sector_t offset;
};

extern const dm_target_type dm_linear_target;
extern const dm_target_type dm_zero_target;

/* Parse the frozen default-key target parameter string without key material. */
extern int dm_default_key_parse_params(const char*text,size_t size,
	dm_default_key_params*params);

/*
 * Fill target with a linear mapping onto device. The target takes over a
 * reference the caller holds on device (blk_disk_get_*), and releases it
 * with the mapped device; on failure the caller keeps it.
 */
extern int dm_target_linear(dm_target*target,sector_t start,sector_t length,gendisk*device,sector_t offset);
extern void dm_target_zero(dm_target*target,sector_t start,sector_t length);

/*
 * Create dm-N from count targets that cover the device from sector 0 without
 * gaps. The table is copied; the targets' references move to the device. label
 * may be NULL. A writable device needs every linear target's device writable.
 */
extern int dm_create(const char*label,const dm_target*targets,size_t count,bool read_only,gendisk**out);
/* Remove a device made by dm_create(); EBUSY while it is open. */
extern int dm_remove(gendisk*disk);

/* kernel/drivers/storage/dm/android-super.c: map the logical partitions of a "super" partition. */
extern int dm_android_super_scan(gendisk*super);

#endif
