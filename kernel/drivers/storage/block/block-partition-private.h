/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_PARTITION_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_PARTITION_PRIVATE_H

#include<kernel/storage/block.h>

extern int blk_partition_add(gendisk*disk,unsigned index,sector_t start,sector_t count,const char*label,const blk_partition_info*info);
extern int blk_parse_eltorito(gendisk*disk);

#endif
