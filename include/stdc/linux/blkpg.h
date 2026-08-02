/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _UAPI_LINUX_BLKPG_H
#define _UAPI_LINUX_BLKPG_H

#include<assert.h>
#include<sys/ioctl.h>

#define BLKPG _IO(0x12,105)

struct blkpg_ioctl_arg{
	int op;
	int flags;
	int datalen;
	void*data;
};

#define BLKPG_ADD_PARTITION    1
#define BLKPG_DEL_PARTITION    2
#define BLKPG_RESIZE_PARTITION 3

#define BLKPG_DEVNAMELTH 64
#define BLKPG_VOLNAMELTH 64

struct blkpg_partition{
	long long start;
	long long length;
	int pno;
	char devname[BLKPG_DEVNAMELTH];
	char volname[BLKPG_VOLNAMELTH];
};

static_assert(sizeof(struct blkpg_ioctl_arg)==12+sizeof(void*)+
	(sizeof(void*)==8?4:0),"blkpg_ioctl_arg ABI size");
static_assert(sizeof(struct blkpg_partition)==152,"blkpg_partition ABI size");

#endif
