/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_BLOCK_VOLUME_PRIVATE_H
#define KERNEL_FS_BLOCK_VOLUME_PRIVATE_H

#include<kernel/fs/filesystem.h>

/* First hook runs under fs_lock; the second runs after the driver releases its claim. */
extern void filesystem_block_volume_begin_release_locked(filesystem*fs);
extern void filesystem_block_volume_end_release(filesystem*fs);

#endif
