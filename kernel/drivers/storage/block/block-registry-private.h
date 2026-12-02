/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_REGISTRY_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_REGISTRY_PRIVATE_H

#include<kernel/storage/block-registry.h>

extern int blk_registry_publish(gendisk*disk);
extern void blk_registry_remove(gendisk*disk);
extern int blk_registry_prepare_partitions(gendisk*const*parts,size_t count);
extern void blk_registry_replace_partitions(gendisk*const*old,size_t count,
	gendisk*const*parts,size_t added);

extern void blk_registry_removing(gendisk*disk);

#endif
