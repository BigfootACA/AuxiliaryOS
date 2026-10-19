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
#include<sys/stat.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>

// the driver a handle should be routed through, NULL when it has none
header_func fs_driver*file_driver(file*fo){
	if(unlikely(!fo||!fo->fs))return NULL;
	return fo->fs->drv;
}

/* Drivers with no seek callbacks keep their shared offset in file.pos. */
header_func bool file_has_generic_pos(file*fo){
	fs_driver*drv=file_driver(fo);
	return fo&&!fo->ops&&drv&&!drv->fs_set_pos&&!drv->fs_get_pos;
}

/*
 * Guards file.refcnt and filesystem.refcnt. Tasks run on several cpus, so a
 * plain int++ would lose updates and eventually free an object that live
 * handles still point at. Never held across mm_mem_free(), a driver callback
 * or the recursive unref of a parent.
 */
extern spinlock fs_lock;
extern int file_write_access_track(file*fo);
extern void file_write_access_drop(file*fo);

extern int file_url_open_mode(
	file**out,const char*url,file_flag flag,mode_t mode
);
/* Drop a filesystem kept mounted by URL access; EINVAL when fs is not one. */
extern int file_url_umount(filesystem*fs);

#endif
