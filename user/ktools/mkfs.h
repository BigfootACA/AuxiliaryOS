/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTOOLS_MKFS_H
#define KTOOLS_MKFS_H

#include"ktools.h"
#include<endian.h>

typedef struct mkfs_disk{
	int fd;
	uint32_t sector;
	uint64_t bytes;
}mkfs_disk;

static inline void put16(void*p,uint16_t v){v=htole16(v);memcpy(p,&v,2);}
static inline void put32(void*p,uint32_t v){v=htole32(v);memcpy(p,&v,4);}
static inline void put64(void*p,uint64_t v){v=htole64(v);memcpy(p,&v,8);}
static inline uint16_t get16(const void*p){uint16_t v;memcpy(&v,p,2);return le16toh(v);}
static inline uint32_t get32(const void*p){uint32_t v;memcpy(&v,p,4);return le32toh(v);}
static inline uint64_t get64(const void*p){uint64_t v;memcpy(&v,p,8);return le64toh(v);}
static inline uint64_t div_up(uint64_t n,uint32_t d){return n/d+!!(n%d);}

typedef int(*mkfs_operation)(mkfs_disk*,uint64_t);
int mkfs_run(int argc,char**argv,mkfs_operation op,bool blocks);
int mkfs_read(mkfs_disk*d,uint64_t off,void*buf,size_t len);
int mkfs_write(mkfs_disk*d,uint64_t off,const void*buf,size_t len);
int mkfs_zero(mkfs_disk*d,uint64_t off,uint64_t len);
int mkfs_uuid(uint8_t uuid[16]);

extern int mkfs_ext4_main(int argc,char**argv);
extern int mkfs_exfat_main(int argc,char**argv);
extern int mkfs_f2fs_main(int argc,char**argv);
extern int resize_ext4_main(int argc,char**argv);
#endif
