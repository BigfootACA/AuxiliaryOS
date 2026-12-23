/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT12/FAT16/FAT32 filesystem driver
 */

#ifndef _KERNEL_FAT_H
#define _KERNEL_FAT_H
#define FAT_MOUNT_NO_RECOVERY (1ULL<<32)
#define FAT_MOUNT_TEST_CRASH (1ULL<<33)
#include<errno.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/block.h>
#ifdef __cplusplus
extern "C"{
#endif

/* Mount a block disk through the regular filesystem mount table. */
extern int fat_mount(file*at,gendisk*disk,const char*name,filesystem**out);

/* Image-backed FAT12/FAT16/FAT32 regression suite. */
extern int fat_selftest(void);

/* Read the on-media 8.3 identity of a regular FAT file without changing it. */
#ifdef CONFIG_FAT_FS
extern int fat_file_get_short_name(file*fo,uint8_t out[11]);
#else
static inline int fat_file_get_short_name(file*fo,uint8_t out[11]){
	(void)fo;
	(void)out;
	return EOPNOTSUPP;
}
#endif

#ifdef __cplusplus
}
#endif
#endif
