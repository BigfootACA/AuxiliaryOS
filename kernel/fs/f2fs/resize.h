/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_RESIZE_H
#define KERNEL_FS_F2FS_RESIZE_H

#include "write.h"

#define F2FS_CP_RESERVED_SEGS 24U
#define F2FS_CP_OVERPROVISION_SEGS 28U
#define F2FS_CP_FREE_SEGS 32U
#define F2FS_SHRINK_RECORD 0x31524a5332465346ULL

typedef struct f2fs_resize_layout {
	uint64_t blocks;
	uint64_t user_blocks;
	uint32_t sections;
	uint32_t segments;
	uint32_t main_segments;
	uint32_t main_end;
	uint32_t reserve_root;
} f2fs_resize_layout;

extern int f2fs_resize_layout_plan(const f2fs_volume*volume,
	uint64_t mapped_blocks,uint32_t sections,uint32_t reserve_root,
	f2fs_resize_layout*out);
extern int f2fs_resize_preflight(optical_super*super,uint32_t sections,
	uint32_t reserve_root);
extern int f2fs_resize_commit(optical_super*super,uint32_t sections,
	uint32_t reserve_root);
extern int f2fs_shrink_replay(optical_super*super,const uint8_t*old,
	const uint8_t*primary,const uint8_t*secondary,uint8_t*result);
extern int f2fs_write_super(optical_super*super,const uint8_t*raw,unsigned copy);

#endif
