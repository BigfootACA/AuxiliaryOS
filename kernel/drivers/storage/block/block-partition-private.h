/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_PARTITION_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_PARTITION_PRIVATE_H

#include<kernel/storage/block.h>
#include<kernel/fs/devtmpfs.h>

typedef struct blk_partition_parser{
	int(*parse)(gendisk*disk,const uint8_t*sector,sector_t ratio);
}blk_partition_parser;

extern unsigned block_extended_minor;
extern uint32_t block_partition_le32(const uint8_t*p);
extern uint64_t block_partition_le64(const uint8_t*p);
extern void block_partition_store_le32(uint8_t*p,uint32_t value);
extern bool block_partition_bytes_zero(const uint8_t*data,size_t length);
extern bool block_partition_name_append(char*name,size_t length,size_t*used,uint32_t codepoint);
extern void block_partition_utf16_name(const uint8_t*entry,size_t entry_size,char*name,size_t length);
extern int blk_partition_add(gendisk*disk,unsigned index,sector_t start,sector_t count,const char*label,const blk_partition_info*info);
extern int blk_partition_add_next(gendisk*disk,sector_t start,sector_t count,const char*label,const blk_partition_info*info);
extern void blk_partition_note(gendisk*disk,const blk_partition_info*info);
extern void blk_partition_scan_fail(gendisk*disk,int error);
extern int blk_del_disk_locked(gendisk*disk);
extern int blk_partition_publish(gendisk*disk,const blk_partition_info*info,const char*label);
extern int blk_parse_eltorito(gendisk*disk);

extern int blk_prepare_disk(gendisk*disk);
extern void blk_disk_device(gendisk*disk,devfs_register_item*item);

#endif
