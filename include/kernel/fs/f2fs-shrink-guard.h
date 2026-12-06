/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_SHRINK_GUARD_H
#define KERNEL_FS_F2FS_SHRINK_GUARD_H

#include<kernel/storage/block.h>

typedef struct f2fs_shrink_identity{
	uint8_t install_id[16];
	/* GPT GUID fields in their on-disk byte order. */
	uint8_t partuuid[16];
	uint8_t disk_guid[16];
	uint64_t old_blocks,new_blocks;
	uint8_t primary_sha256[32];
}f2fs_shrink_identity;

typedef struct f2fs_shrink_locator{
	/* Segment-aligned start and scan limit, in 4 KiB blocks. */
	uint32_t first,blocks;
}f2fs_shrink_locator;

/* ENOBUFS means shrink.backup_space. The supplied identity is plan-bound. */
/* The view must be the default-key mapping of the identified raw partition. */
extern int f2fs_shrink_guard_plan(gendisk*view,gendisk*raw,const f2fs_shrink_identity*identity,uint32_t reserve_root);
extern int f2fs_shrink_guard_run(gendisk*view,gendisk*raw,const f2fs_shrink_identity*identity,uint32_t reserve_root);
extern int f2fs_shrink_guard_verify(gendisk*view,uint64_t expected_blocks);
/* Caller opens the raw partition by PARTUUID, with GPT changes excluded. */
extern int f2fs_shrink_guard_recover(gendisk*raw,const f2fs_shrink_identity*identity);
/* Only after Verify succeeds and the caller has torn down the keyed view. */
extern int f2fs_shrink_guard_mark_verified(gendisk*raw,const f2fs_shrink_identity*identity);

#endif
