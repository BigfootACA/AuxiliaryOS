/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_H
#define KERNEL_FS_F2FS_H
#include<kernel/storage/block.h>
extern int f2fs_readonly_probe(gendisk*disk);
extern int f2fs_probe_superblock_magic(gendisk *disk);
#endif
