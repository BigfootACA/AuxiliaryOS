/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_H
#define KERNEL_FS_F2FS_H
#include<kernel/storage/block.h>
extern int f2fs_readonly_probe(gendisk*disk);
extern int f2fs_probe_superblock_magic(gendisk *disk);
/* Metadata ciphertext must decode to two coherent superblocks and a clean CP. */
extern int f2fs_verify_default_key(gendisk*disk);
/* Offline maintenance only; callers must require explicit user authorization.
 * Zero sections replays a committed shrink. On success the caller may shorten
 * the mapping to *blocks 4096-byte blocks. */
extern int f2fs_shrink(gendisk*disk,uint32_t sections,uint32_t reserve_root,
	uint64_t*blocks);
#endif
