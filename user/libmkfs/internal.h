/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LIBMKFS_INTERNAL_H
#define LIBMKFS_INTERNAL_H

#include<defines.h>
#include<endian.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"formatter.h"

#define MKFS_BLKSSZGET 0x1268U
#define MKFS_BLKGETSIZE64 0x80081272U

typedef struct mkfs_disk{
	int fd;
	uint32_t sector;
	uint64_t bytes;
	bool dirty;
	bool old_metadata_dirty;
}mkfs_disk;

static inline void put16(void*p,uint16_t v){v=htole16(v);memcpy(p,&v,2);}
static inline void put32(void*p,uint32_t v){v=htole32(v);memcpy(p,&v,4);}
static inline void put64(void*p,uint64_t v){v=htole64(v);memcpy(p,&v,8);}
static inline uint16_t get16(const void*p){uint16_t v;memcpy(&v,p,2);return le16toh(v);}
static inline uint32_t get32(const void*p){uint32_t v;memcpy(&v,p,4);return le32toh(v);}
static inline uint64_t get64(const void*p){uint64_t v;memcpy(&v,p,8);return le64toh(v);}
static inline uint64_t div_up(uint64_t n,uint32_t d){return n/d+!!(n%d);}

extern int mkfs_read(mkfs_disk*disk,uint64_t offset,void*buffer,size_t length);
extern int mkfs_write(mkfs_disk*disk,uint64_t offset,const void*buffer,size_t length);
extern int mkfs_zero(mkfs_disk*disk,uint64_t offset,uint64_t length);
extern int mkfs_uuid(uint8_t uuid[16]);
extern int mkfs_target_range(int fd,uint64_t*start,uint64_t*size);
extern int mkfs_target_validate(int fd,uint64_t start,uint64_t size);
extern int mkfs_invalidate(mkfs_disk*disk,enum mkfs_fs_type filesystem);
extern int mkfs_invalidate_ext4(mkfs_disk*disk,uint64_t block_size,
	uint32_t blocks_per_group,bool sparse);
extern int mkfs_ext4_format_invalidate(mkfs_disk*disk,enum mkfs_fs_profile profile);
extern int mkfs_exfat_format(mkfs_disk*disk,uint64_t blocks);
extern int mkfs_f2fs_format(mkfs_disk*disk,uint64_t blocks);
extern int mkfs_ext4_format(mkfs_disk*disk,enum mkfs_fs_profile profile);
extern uint32_t mkfs_ext4_crc32c(uint32_t crc,const void*data,size_t length);
extern uint16_t mkfs_ext4_crc16(uint16_t crc,const void*data,size_t length);
extern uint32_t mkfs_ext4_inode_seed(uint32_t seed,uint32_t number,uint32_t generation);
extern uint16_t mkfs_ext4_group_checksum(const uint8_t uuid[16],bool metadata,
	uint32_t group,const uint8_t*descriptor,size_t length);

#endif
