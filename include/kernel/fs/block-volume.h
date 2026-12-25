/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_BLOCK_VOLUME_H
#define KERNEL_FS_BLOCK_VOLUME_H

#include<kernel/fs/filesystem.h>

/*
 * Open an anonymous block-backed root. Live roots share a superblock by stable
 * disk/media identity. The cache owns no filesystem or physical-device pin;
 * the last file release drains the superblock before allowing a new opener.
 */
extern int file_open_block_volume(fs_driver*driver,uint64_t disk_id,bool read_only,file**root);
/* read_only=false is explicit consent to request writable admission. */
extern int file_probe_block_volume(fs_driver*driver,uint64_t disk_id,file**root);
/* As a probe it only reads and claims nothing, so it goes on a disk that is in
 * use. But it may stay open: the disk's removal does not wait for it, as it does
 * for a probe, and says that the disk is busy. */
extern int file_view_block_volume(fs_driver*driver,uint64_t disk_id,file**root);
extern int file_open_block_volume_ex(
	fs_driver*driver,uint64_t disk_id,bool read_only,uint64_t mount_flags,file**root
);

#endif
