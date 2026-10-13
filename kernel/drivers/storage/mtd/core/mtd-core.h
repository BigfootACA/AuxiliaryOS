/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_STORAGE_MTD_CORE_MTD_CORE_H
#define _KERNEL_DRIVERS_STORAGE_MTD_CORE_MTD_CORE_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <list.h>
#include <linux/blkpg.h>
#include <mtd/mtd-abi.h>
#include <kernel/core/spinlock.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/storage/mtd.h>

#define MTD_CHAR_MAJOR 90
#define BLKRRPART _IO(0x12,95)

typedef struct mtd_file_info{
	mtd_info*mtd;
	enum mtd_file_modes mode;
}mtd_file_info;

extern int mtd_get_live(mtd_info*mtd);
extern void mtd_put_live(mtd_info*mtd);
extern int mtd_file_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result);
extern const file_operations mtd_file_operations;

#endif
