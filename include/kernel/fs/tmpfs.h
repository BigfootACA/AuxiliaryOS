/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_TMPFS_H
#define KERNEL_FS_TMPFS_H

#include<stddef.h>
#include<kernel/fs/filesystem.h>

extern int tmpfs_create_anon_file(size_t size,file**out);

#endif
