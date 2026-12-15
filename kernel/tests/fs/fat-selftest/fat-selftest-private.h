/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_FS_FAT_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_FS_FAT_SELFTEST_PRIVATE_H

#include"../../../fs/fat/fat.h"
#include<kernel/mm/writeback.h>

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
	filesystem*closing_fs;
	request_queue queue;
	fat_test_sector*sectors;
	unsigned submits;
	unsigned flushes;
	unsigned reads;
	unsigned writes;
	unsigned crash_after;
	unsigned failed_writes;
	bool crashed;
	bool fail_write;
	bool fail_write_once;
	bool fail_write_partial_once;
	bool cancel_write_once;
	bool fail_read;
	bool fail_read_enomem;
	sector_t fail_write_sector;
	sector_t fail_read_sector;
	sector_t fail_write_from;
	sector_t crash_write_sector;
	unsigned crash_write_count;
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
extern int fat_test_disk_init_geometry(
	fat_test_disk*td,fat_kind kind,uint32_t total,uint32_t spf,
	uint16_t reserved,uint16_t root_entries,uint8_t fats
);
extern int fat_test_disk_logfs(fat_test_disk*td);
extern int fat_test_image_entry(fat_test_disk*td,fat_kind kind,uint32_t cluster,uint32_t value);
extern int fat_test_image_entry_get(fat_test_disk*td,fat_kind kind,unsigned copy,uint32_t cluster,uint32_t*value);
extern int fat_test_image_entry_set_copy(fat_test_disk*td,fat_kind kind,unsigned copy,uint32_t cluster,uint32_t value);
extern int fat_test_image_fsinfo_get(fat_test_disk*td,uint32_t*value);
extern int fat_test_image_fsinfo_set(fat_test_disk*td,uint32_t value);
extern int fat_test_image_read(fat_test_disk*td,uint64_t off,void*data,size_t len);
extern int fat_test_image_write(fat_test_disk*td,uint64_t off,const void*data,size_t len);
extern int fat_test_mount_open(fat_test_disk*td,fat_test_mount*mount);
extern int fat_test_mount_open_options(
	fat_test_disk*td,fat_test_mount*mount,const char*options
);
extern int fat_test_mount_open_flags(fat_test_disk*td,fat_test_mount*mount,uint64_t flags);
extern int fat_test_mount_disk(gendisk*disk,fat_test_mount*mount,uint64_t flags);
extern int fat_test_mount_close(fat_test_mount*mount);
extern int fat_test_create(file*root,const char*name,file**out);
extern uint8_t fat_test_pattern(size_t i);
extern bool fat_test_is_zero(const uint8_t*data,size_t len);
extern int fat_test_fat12_entries(fat_test_mount*mount);
extern int fat_test_cross_cluster(file*root);
extern int fat_test_sparse(file*root);
extern int fat_test_lfn(file*root);
extern int fat_test_aliases(file*root);
extern int fat_test_unlink_open(file*root);
extern int fat_selftest(void);
extern int fat_test_truncated(void);
extern int fat_test_options(void);

#endif
