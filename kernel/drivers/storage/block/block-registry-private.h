/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_REGISTRY_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_REGISTRY_PRIVATE_H

#include<kernel/storage/block-registry.h>

extern int blk_registry_publish(gendisk*disk);
extern void blk_registry_remove(gendisk*disk);

#endif
