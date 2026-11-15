/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_FS_FAT_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_FS_FAT_SELFTEST_PRIVATE_H

#include"../../../fs/fat/fat.h"

typedef struct fat_test_sector fat_test_sector;
typedef struct fat_test_disk fat_test_disk;
typedef struct fat_test_mount fat_test_mount;

struct fat_test_sector{
	fat_test_sector*next;
	sector_t sector;
	uint8_t data[BLOCK_SECTOR_SIZE];
};

struct fat_test_disk{
	gendisk disk;
	request_queue queue;
	fat_test_sector*sectors;
	unsigned flushes;
	unsigned reads;
};

struct fat_test_mount{
	filesystem*fs;
	file*root;
};

extern size_t fat_test_passed;
extern size_t fat_test_failed;
extern bool fat_test_check(bool ok,const char*what);
extern void fat_test_disk_destroy(fat_test_disk*td);
extern int fat_test_disk_init(fat_test_disk*td,fat_kind kind);
extern int fat_test_image_entry(fat_test_disk*td,fat_kind kind,uint32_t cluster,uint32_t value);
extern int fat_test_mount_open(fat_test_disk*td,fat_test_mount*mount);
extern int fat_test_mount_open_options(
	fat_test_disk*td,fat_test_mount*mount,const char*options
);
extern int fat_test_mount_close(fat_test_mount*mount);
extern int fat_test_create(file*root,const char*name,file**out);
extern uint8_t fat_test_pattern(size_t i);
extern bool fat_test_is_zero(const uint8_t*data,size_t len);
extern int fat_test_fat12_entries(fat_test_mount*mount);
extern int fat_test_cross_cluster(file*root);
extern int fat_test_sparse(file*root);
extern int fat_test_lfn(file*root);
extern int fat_test_unlink_open(file*root);
extern int fat_selftest(void);
extern int fat_test_truncated(void);
extern int fat_test_options(void);

#endif
