/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_BLOCK_COMMON_H
#define KTOOLS_BLOCK_COMMON_H

#include"ktools.h"

#define KTOOL_BLKROGET 0x125EU
#define KTOOL_BLKSSZGET 0x1268U
#define KTOOL_BLKGETSIZE64 0x80081272U

typedef struct ktool_block_device{
	char name[128];
	char path[256];
	char parent[128];
	struct stat stat;
	uint64_t size;
	unsigned logical_sector;
	bool have_size;
	bool have_logical_sector;
	bool have_read_only;
	bool read_only;
	bool partition;
	bool scsi;
	bool virtio;
	bool nvme;
}ktool_block_device;

int ktool_block_scan(const char*root,ktool_block_device**devices,size_t*count);
int ktool_block_load(const char*root,const char*spec,ktool_block_device*device);
void ktool_block_free(ktool_block_device*devices);
void ktool_block_sort(ktool_block_device*devices,size_t count);
bool ktool_block_is_empty(const ktool_block_device*device);
unsigned ktool_block_rounded_fraction(uint64_t remainder,uint64_t unit,
	unsigned scale);
char*ktool_block_format_size(char*buffer,size_t size,uint64_t value,
	bool bytes,bool decimal);
char*ktool_block_format_mode(char*buffer,size_t size,uint32_t mode);

#endif
