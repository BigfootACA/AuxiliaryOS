/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_MTD_H
#define _KERNEL_MTD_H
#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

struct device;
union of_node;
struct mtd_info;
struct mtd_erase_info;

typedef struct mtd_info mtd_info;
typedef struct mtd_erase_info mtd_erase_info;

typedef int(*mtd_read_fn)(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf);
typedef int(*mtd_write_fn)(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf);
typedef int(*mtd_erase_fn)(mtd_info*mtd,mtd_erase_info*erase);
typedef int(*mtd_read_oob_fn)(
	mtd_info*mtd,uint64_t from,uint32_t ooboffs,
	size_t len,size_t*retlen,void*buf
);
typedef int(*mtd_write_oob_fn)(
	mtd_info*mtd,uint64_t to,uint32_t ooboffs,
	size_t len,size_t*retlen,const void*buf
);
typedef int(*mtd_block_isbad_fn)(mtd_info*mtd,uint64_t offset);
typedef int(*mtd_block_markbad_fn)(mtd_info*mtd,uint64_t offset);

#define MTD_ABSENT       0
#define MTD_RAM          1
#define MTD_ROM          2
#define MTD_NORFLASH     3
#define MTD_NANDFLASH    4

#define MTD_WRITEABLE    0x00000400U
#define MTD_BIT_WRITEABLE 0x00000800U
#define MTD_NO_ERASE     0x00001000U
#define MTD_POWERUP_LOCK 0x00002000U

struct mtd_erase_info{
	uint64_t addr;
	uint64_t len;
};

struct mtd_info{
	const char*name;
	uint8_t type;
	uint32_t flags;
	uint64_t size;
	uint32_t erasesize;
	uint32_t writesize;
	uint32_t oobsize;
	uint32_t oobavail;
	uint32_t ecc_strength;
	uint32_t ecc_step_size;
	uint32_t ecc_corrected;
	uint32_t ecc_failed;
	uint32_t badblocks;
	uint32_t bbtblocks;
	int index;
	struct device*dev;
	mtd_info*parent;
	uint64_t offset;
	void*priv;
	mtd_read_fn _read;
	mtd_write_fn _write;
	mtd_erase_fn _erase;
	mtd_read_oob_fn _read_oob;
	mtd_write_oob_fn _write_oob;
	mtd_block_isbad_fn _block_isbad;
	mtd_block_markbad_fn _block_markbad;
	mtd_info*next;
	unsigned users;
	bool registered;
	bool unregistering;
};
#define HAVE_mtd_info

extern int mtd_register(mtd_info*mtd);
extern int mtd_unregister(mtd_info*mtd);
extern int mtd_del_partitions(mtd_info*parent);
extern int mtd_del_partition(mtd_info*parent,int index);
extern int add_mtd_device(mtd_info*mtd);
extern mtd_info*mtd_get_by_index(int index);
extern mtd_info*mtd_get_by_name(const char*name);
extern mtd_info*get_mtd_device(mtd_info*mtd,int index);
extern mtd_info*get_mtd_device_nm(const char*name);
extern mtd_info*mtd_get_live_by_name(const char*name);
extern int mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf);
extern int mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf);
extern int mtd_erase(mtd_info*mtd,uint64_t addr,uint64_t len);
extern int mtd_read_oob(
	mtd_info*mtd,uint64_t from,uint32_t ooboffs,size_t len,size_t*retlen,
	void*buf
);
extern int mtd_write_oob(
	mtd_info*mtd,uint64_t to,uint32_t ooboffs,size_t len,size_t*retlen,
	const void*buf
);
extern int mtd_block_isbad(mtd_info*mtd,uint64_t offset);
extern int mtd_block_markbad(mtd_info*mtd,uint64_t offset);
extern int mtd_add_partition(mtd_info*parent,const char*name,uint64_t offset,uint64_t size,bool readonly,mtd_info**out);
extern bool mtd_partition_overlaps(mtd_info*parent,uint64_t offset,uint64_t size);
extern int mtd_parse_fixed_partitions(mtd_info*parent,union of_node*node);
extern int mtd_ram_register(mtd_info*mtd,const char*name,void*memory,uint64_t size,uint32_t erasesize);

#ifdef __cplusplus
}
#endif
#endif
