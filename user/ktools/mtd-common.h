/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_MTD_COMMON_H
#define KTOOLS_MTD_COMMON_H

#include"ktools.h"
#include<limits.h>
#include<mtd/mtd-abi.h>

#define KTOOL_MTD_MAJOR 90

typedef struct ktool_mtd_device{
	char path[64];
	unsigned index;
	struct mtd_info_user info;
}ktool_mtd_device;

int ktool_mtd_open(const char*spec,int flags,char*path,size_t path_size);
int ktool_mtd_get_info(int fd,struct mtd_info_user*info);
int ktool_mtd_scan(ktool_mtd_device**devices,size_t*count);
void ktool_mtd_scan_free(ktool_mtd_device*devices);
bool ktool_mtd_parse_size(const char*value,uint64_t*out);
int ktool_mtd_seek(int fd,uint64_t offset);
int ktool_mtd_read_full(int fd,void*buffer,size_t length);
int ktool_mtd_erase(int fd,uint64_t start,uint64_t length);
const char*ktool_mtd_type_name(uint8_t type);
char*ktool_mtd_format_size(char*buffer,size_t size,uint64_t value,
	bool bytes,bool si);

int flash_erase_main(int argc,char**argv);
int flash_eraseall_main(int argc,char**argv);
int flashcp_main(int argc,char**argv);
int lsmtd_main(int argc,char**argv);
int mtd_debug_main(int argc,char**argv);
int mtdinfo_main(int argc,char**argv);
int mtdpart_main(int argc,char**argv);

#endif
