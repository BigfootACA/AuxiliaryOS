/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_EXFAT_EXFAT_H
#define KERNEL_FS_EXFAT_EXFAT_H

#include"../optical/optical.h"

#define EXFAT_MAGIC 0x2011bab0U
#define EXFAT_ROOT_INO 1U
#define EXFAT_ENTRY_SIZE 32U
#define EXFAT_NAME_UNITS 15U
#define EXFAT_NAME_MAX 255U
#define EXFAT_DIRECTORY_MAX (64U*1024U*1024U)

#define EXFAT_ATTR_READONLY 0x0001U
#define EXFAT_ATTR_SUBDIR 0x0010U

#define EXFAT_ALLOC_POSSIBLE 0x01U
#define EXFAT_ALLOC_NO_FAT 0x02U

#define EXFAT_END_CLUSTER 0xfffffff8U
#define EXFAT_BAD_CLUSTER 0xfffffff7U

typedef struct exfat_volume{
	uint32_t sector_size;
	uint32_t sectors_per_cluster;
	uint32_t cluster_size;
	uint32_t fat_offset;
	uint32_t fat_length;
	uint32_t cluster_offset;
	uint32_t cluster_count;
	uint32_t root_cluster;
	uint32_t used_clusters;
	uint16_t*upcase;
	uint16_t volume_flags;
	uint8_t number_of_fats;
}exfat_volume;

typedef struct exfat_entry{
	uint64_t size;
	uint64_t valid_size;
	uint64_t allocated;
	uint32_t start_cluster;
	uint16_t attributes;
	uint8_t flags;
	char name[FILE_NAME_MAX];
	file_type type;
	file_times times;
	int64_t birth;
}exfat_entry;

header_func exfat_volume*exfat_volume_of(optical_super*super){
	return super?super->private:NULL;
}

extern int exfat_load_root(optical_super*super);
extern int exfat_entry_set(optical_node*directory,uint64_t location,exfat_entry*entry);
extern uint64_t exfat_ino_for_entry(optical_node*directory,uint64_t location);
extern int exfat_load_entry(optical_node*directory,uint64_t location,optical_node**node);
extern int exfat_next(optical_node*directory,uint64_t*cursor,optical_entry*entry);
extern bool exfat_name_equal(optical_super*super,const char*left,const char*right);

#endif
