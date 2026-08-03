/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style block device interface
 *
 */

#ifndef _KERNEL_BLOCK_H
#define _KERNEL_BLOCK_H
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<sys/stat.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>
#ifdef __cplusplus
extern "C"{
#endif

#define BLOCK_SECTOR_SIZE 512U
#define BLOCK_MAX_PARTITIONS 4U
#define BLKROGET 0x125EU
#define BLKROSET 0x125DU
#define BLKSSZGET 0x1268U
#define BLKGETSIZE64 0x80081272U

typedef uint64_t sector_t;
typedef struct bio_vec bio_vec;
typedef struct bio bio;
typedef struct request request;
typedef struct request_queue request_queue;
typedef struct gendisk gendisk;
typedef struct block_device_operations block_device_operations;
typedef void(*bio_end_io_t)(bio*bio);

typedef enum bio_op{
	BIO_READ,
	BIO_WRITE,
	BIO_FLUSH,
}bio_op;

struct bio_vec{
	void*data;
	size_t len;
};

struct bio{
	gendisk*disk;
	sector_t sector;
	bio_op op;
	bio_vec*vecs;
	size_t vec_count;
	size_t bytes;
	int status;
	completion done;
	bio_end_io_t end_io;
	void*private;
};

struct request{
	bio*bio;
	request*next;
	completion done;
};

struct request_queue{
	spinlock lock;
	request*head;
	request*tail;
	bool active;
};

struct block_device_operations{
	int(*submit)(gendisk*disk,bio*bio);
	int(*flush)(gendisk*disk);
};

struct gendisk{
	char name[FILE_NAME_MAX];
	dev_t dev;
	sector_t capacity;
	sector_t start_sector;
	unsigned logical_block_size;
	bool read_only;
	request_queue*queue;
	const block_device_operations*ops;
	void*private;
	gendisk*parent;
	gendisk*partitions[BLOCK_MAX_PARTITIONS];
	/* Claims are kept on the whole-disk ancestor and cover its partitions. */
	spinlock claim_lock;
	void*claim_holder;
	unsigned claim_count;
};

extern void blk_queue_init(request_queue*queue);
extern void bio_endio(bio*bio,int status);
extern int submit_bio(bio*bio);
extern int blk_read(gendisk*disk,sector_t sector,void*data,size_t bytes);
extern int blk_write(gendisk*disk,sector_t sector,const void*data,size_t bytes);
extern int blk_flush(gendisk*disk);
extern int blk_claim(gendisk*disk,void*holder);
extern void blk_release(gendisk*disk,void*holder);
extern bool blk_claimed(gendisk*disk);
extern int add_disk(gendisk*disk);
extern int blk_parse_mbr(gendisk*disk);
extern int ramdisk_create(const char*name,dev_t dev,size_t bytes,gendisk**out);
extern void block_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
