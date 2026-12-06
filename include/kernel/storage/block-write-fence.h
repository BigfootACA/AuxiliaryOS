/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_STORAGE_BLOCK_WRITE_FENCE_H
#define KERNEL_STORAGE_BLOCK_WRITE_FENCE_H

#include<kernel/storage/block.h>

typedef struct blk_write_fence{
	const uint8_t*allowed; /* Most significant bit first. */
	sector_t units;
	unsigned unit_sectors;
	sector_t guarded_units,armed_unit;
	void*owner;
}blk_write_fence;

/* The owner must hold the whole view exclusively and keep the map alive.
 * Install or replace only while the owner's I/O is quiescent. */
extern int blk_write_fence_set(gendisk*disk,const blk_write_fence*fence);
extern void blk_write_fence_clear(gendisk*disk,void*owner);

#endif
