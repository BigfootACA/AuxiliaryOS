/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_MOUNT_TABLE_H
#define TOOLBOX_MOUNT_TABLE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/mount.h>

#define TOOLBOX_MOUNT_SOURCE_MAX 1024
#define TOOLBOX_MOUNT_TARGET_MAX 1024
#define TOOLBOX_MOUNT_TYPE_MAX   256
#define TOOLBOX_MOUNT_OPTIONS_MAX 512

struct toolbox_mount_info{
	uint32_t size;
	uint32_t reserved;
	uint64_t mount_id;
	uint64_t dev;
	uint64_t flags;
	char source[TOOLBOX_MOUNT_SOURCE_MAX];
	char target[TOOLBOX_MOUNT_TARGET_MAX];
	char filesystemtype[TOOLBOX_MOUNT_TYPE_MAX];
	char options[TOOLBOX_MOUNT_OPTIONS_MAX];
};

int mount_table_snapshot(struct toolbox_mount_info**entries,size_t*count);
bool mount_path_contains(const char*mountpoint,const char*path);
const struct toolbox_mount_info*mount_table_for_path(
	const struct toolbox_mount_info*entries,size_t count,const char*path
);

#endif
