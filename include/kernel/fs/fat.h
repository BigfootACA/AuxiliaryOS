/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT12/FAT16/FAT32 filesystem driver
 */

#ifndef _KERNEL_FAT_H
#define _KERNEL_FAT_H
#include<kernel/fs/filesystem.h>
#include<kernel/storage/block.h>
#ifdef __cplusplus
extern "C"{
#endif

/* Mount a block disk through the regular filesystem mount table. */
extern int fat_mount(file*at,gendisk*disk,const char*name,filesystem**out);

/* Image-backed FAT12/FAT16/FAT32 regression suite. */
extern int fat_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
