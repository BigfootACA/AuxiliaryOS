/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FS_FIEMAP_H
#define KERNEL_FS_FIEMAP_H

#include<stdbool.h>
#include<stdint.h>
#include<defines.h>
#include<linux/fiemap.h>

struct file;
struct mm_struct;

typedef struct fiemap_ctx{
	uint64_t start;
	uint64_t end;
	uint32_t flags;
	uint32_t limit;
	uint32_t mapped;
	struct mm_struct*mm;
	uintn_t out_addr;
	struct fiemap_extent pending;
	bool has_pending;
	bool more_after;
	bool stop;
	int error;
}fiemap_ctx;

extern int vfs_fiemap_emit(
	fiemap_ctx*ctx,uint64_t logical,uint64_t physical,
	uint64_t length,uint32_t flags
);
extern int vfs_fiemap_ioctl(
	struct file*fo,uint64_t value,
	struct mm_struct*mm,intn_t*result
);

extern int vfs_fiemap_range(struct file*fo,uint64_t start,uint64_t length,uint32_t flags,
	struct fiemap_extent*extents,uint32_t capacity,uint32_t*mapped_out);
#endif
