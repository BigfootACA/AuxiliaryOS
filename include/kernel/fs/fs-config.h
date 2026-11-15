/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_CONFIG_H
#define KERNEL_FS_CONFIG_H
#include<sys/types.h>
#include<sys/stat.h>
extern void fs_config_apply(const char*path,uid_t*uid,gid_t*gid,mode_t*mode);
#endif
