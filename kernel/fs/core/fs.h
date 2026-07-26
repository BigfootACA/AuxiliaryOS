/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Filesystem core internal header
 *
 */

#ifndef _KERNEL_FS_INTERNAL_H
#define _KERNEL_FS_INTERNAL_H
#define TAG "fs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/filesystem.h>

// the driver a handle should be routed through, NULL when it has none
header_func fs_driver*file_driver(file*fo){
	if(unlikely(!fo||!fo->fs))return NULL;
	return fo->fs->drv;
}

#endif
